use std::collections::HashMap;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, OnceLock};

use base64::alphabet;
use base64::engine::{general_purpose::NO_PAD, DecodePaddingMode, GeneralPurpose};
use base64::Engine as _;

// Same 60 MiB slice the recovery bundle reserves for its room-key export.
pub(crate) const MAX_KEY_EXPORT_BYTES: u64 = 60 * 1024 * 1024;
pub(crate) const MAX_WORK_FACTOR: u32 = 1_000_000;

const ARMOR_BEGIN: &str = "-----BEGIN MEGOLM SESSION DATA-----";
const ARMOR_END: &str = "-----END MEGOLM SESSION DATA-----";
const SUPPORTED_VERSION: u8 = 1;
const FIXED_BYTES: usize = 1 + 16 + 16 + 4 + 32;
const ROUNDS_OFFSET: usize = 1 + 16 + 16;

const BASE64: GeneralPurpose = GeneralPurpose::new(
    &alphabet::STANDARD,
    NO_PAD.with_decode_padding_mode(DecodePaddingMode::Indifferent),
);

static IMPORT_PERMIT_HELD: AtomicBool = AtomicBool::new(false);
static STAGING_SERIAL: AtomicU64 = AtomicU64::new(0);

#[derive(Debug, PartialEq, Eq)]
pub(crate) enum ImportError {
    Read(String),
    NotRegularFile,
    TooLarge(u64),
    Malformed(&'static str),
    UnsupportedVersion(u8),
    UnsupportedWorkFactor(u32),
}

impl ImportError {
    pub(crate) fn category(&self) -> &'static str {
        match self {
            Self::Read(_) => "read_failed",
            Self::NotRegularFile | Self::Malformed(_) | Self::UnsupportedVersion(_) => {
                "invalid_file"
            }
            Self::TooLarge(_) => "file_too_large",
            Self::UnsupportedWorkFactor(_) => "unsupported_work_factor",
        }
    }

    pub(crate) fn message(&self) -> String {
        match self {
            Self::Read(err) => {
                format!("Lightning could not read the selected file: {err}")
            }
            Self::NotRegularFile => {
                "The selected path is not a regular file.".to_owned()
            }
            Self::TooLarge(size) => format!(
                "The selected room-key export is {size} bytes; Lightning imports files up to {} MiB.",
                MAX_KEY_EXPORT_BYTES / (1024 * 1024)
            ),
            Self::Malformed(_) => {
                "The selected file is not a valid encrypted Matrix room-key export."
                    .to_owned()
            }
            Self::UnsupportedVersion(version) => format!(
                "The selected file uses unsupported Matrix room-key export version {version}."
            ),
            Self::UnsupportedWorkFactor(rounds) => format!(
                "The selected file asks for {rounds} key-derivation rounds; Lightning imports exports with 1 to {MAX_WORK_FACTOR} rounds."
            ),
        }
    }
}

pub(crate) struct EncryptedSnapshot {
    dir: PathBuf,
    file: PathBuf,
}

impl EncryptedSnapshot {
    pub(crate) fn path(&self) -> &Path {
        &self.file
    }

    // A detached blocking import may still hold the path after its waiter is
    // gone, so cleanup is explicit rather than a drop.
    pub(crate) fn cleanup(self) {
        let _ = std::fs::remove_dir_all(&self.dir);
    }

    // Hand the directory to the blocking reader so runtime retirement cannot
    // remove it before the reader has opened and finished with it.
    pub(crate) fn into_owner(self) -> SnapshotOwner {
        SnapshotOwner { dir: self.dir }
    }
}

pub(crate) struct SnapshotOwner {
    dir: PathBuf,
}

impl Drop for SnapshotOwner {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.dir);
    }
}

pub(crate) struct ImportPermit {
    _private: Arc<PermitGuard>,
}

struct PermitGuard;

impl Drop for PermitGuard {
    fn drop(&mut self) {
        IMPORT_PERMIT_HELD.store(false, Ordering::SeqCst);
    }
}

impl ImportPermit {
    // A detached blocking import can outlive its async waiter, so a share is
    // moved into the blocking reader; the permit clears only with the last
    // owner, after the work it guards has stopped.
    pub(crate) fn share(&self) -> Self {
        Self {
            _private: Arc::clone(&self._private),
        }
    }

    pub(crate) fn release(self) {
        drop(self);
    }
}

// Ownership of an import reader that can outlive its handle: the async task
// and every blocking reader hold a clone, so retirement only sees completion
// after both the task and the actual decrypt have stopped.
pub(crate) struct ImportReceipt {
    async_done: AtomicBool,
    blocking_active: AtomicUsize,
    retired_token: AtomicU64,
}

impl ImportReceipt {
    pub(crate) fn new() -> Arc<Self> {
        Arc::new(Self {
            async_done: AtomicBool::new(false),
            blocking_active: AtomicUsize::new(0),
            retired_token: AtomicU64::new(0),
        })
    }

    pub(crate) fn ready(&self) -> bool {
        self.async_done.load(Ordering::SeqCst)
            && self.blocking_active.load(Ordering::SeqCst) == 0
    }
}

// Dropped when the queued import task finishes or is cancelled, not when
// its join handle is detached.
pub(crate) struct AsyncReader {
    receipt: Arc<ImportReceipt>,
}

impl AsyncReader {
    pub(crate) fn new(receipt: Arc<ImportReceipt>) -> Self {
        Self { receipt }
    }
}

impl Drop for AsyncReader {
    fn drop(&mut self) {
        self.receipt.async_done.store(true, Ordering::SeqCst);
    }
}

// Dropped by the blocking decrypt itself; a cancelled async waiter does not
// clear it, so the receipt stays pending until the reader returns.
pub(crate) struct BlockingReader {
    receipt: Arc<ImportReceipt>,
}

impl ImportReceipt {
    pub(crate) fn begin_blocking(self: &Arc<Self>) -> BlockingReader {
        self.blocking_active.fetch_add(1, Ordering::SeqCst);
        BlockingReader {
            receipt: Arc::clone(self),
        }
    }
}

impl Drop for BlockingReader {
    fn drop(&mut self) {
        self.receipt
            .blocking_active
            .fetch_sub(1, Ordering::SeqCst);
    }
}

static RETIRED_SERIAL: AtomicU64 = AtomicU64::new(1);

fn retired_receipts() -> &'static Mutex<HashMap<u64, Arc<ImportReceipt>>> {
    static REGISTRY: OnceLock<Mutex<HashMap<u64, Arc<ImportReceipt>>>> =
        OnceLock::new();
    REGISTRY.get_or_init(|| Mutex::new(HashMap::new()))
}

// Registers a receipt that outlived its handle's join budget and returns the
// stable token the bridge polls after the handle is gone. Idempotent so a
// second shutdown call cannot orphan an earlier token.
pub(crate) fn register_retired_receipt(receipt: &Arc<ImportReceipt>) -> u64 {
    let existing = receipt.retired_token.load(Ordering::SeqCst);
    if existing != 0 {
        return existing;
    }
    let token = RETIRED_SERIAL.fetch_add(1, Ordering::SeqCst);
    if receipt
        .retired_token
        .compare_exchange(0, token, Ordering::SeqCst, Ordering::SeqCst)
        .is_err()
    {
        return receipt.retired_token.load(Ordering::SeqCst);
    }
    if let Ok(mut guard) = retired_receipts().lock() {
        guard.insert(token, Arc::clone(receipt));
    }
    token
}

pub(crate) fn retired_receipt_complete(token: u64) -> bool {
    retired_receipts()
        .lock()
        .ok()
        .and_then(|guard| guard.get(&token).map(|receipt| receipt.ready()))
        .unwrap_or(false)
}

pub(crate) fn forget_retired_receipt(token: u64) {
    if let Ok(mut guard) = retired_receipts().lock() {
        guard.remove(&token);
    }
}

// One processwide permit: a second account must not start another PBKDF2
// while the first blocking import still runs.
pub(crate) fn try_acquire_import_permit() -> Option<ImportPermit> {
    IMPORT_PERMIT_HELD
        .compare_exchange(false, true, Ordering::SeqCst, Ordering::SeqCst)
        .ok()
        .map(|_| ImportPermit {
            _private: Arc::new(PermitGuard),
        })
}

pub(crate) fn prepare_path(path: &Path) -> Result<EncryptedSnapshot, ImportError> {
    let file = std::fs::File::open(path).map_err(|err| ImportError::Read(err.to_string()))?;
    let metadata = file
        .metadata()
        .map_err(|err| ImportError::Read(err.to_string()))?;
    if !metadata.is_file() {
        return Err(ImportError::NotRegularFile);
    }
    if metadata.len() > MAX_KEY_EXPORT_BYTES {
        return Err(ImportError::TooLarge(metadata.len()));
    }
    let mut bytes = Vec::with_capacity(metadata.len() as usize);
    let read = file
        .take(MAX_KEY_EXPORT_BYTES + 1)
        .read_to_end(&mut bytes)
        .map_err(|err| ImportError::Read(err.to_string()))?;
    if read as u64 > MAX_KEY_EXPORT_BYTES {
        return Err(ImportError::TooLarge(read as u64));
    }
    prepare_bytes(&bytes)
}

pub(crate) fn prepare_bytes(bytes: &[u8]) -> Result<EncryptedSnapshot, ImportError> {
    if bytes.len() as u64 > MAX_KEY_EXPORT_BYTES {
        return Err(ImportError::TooLarge(bytes.len() as u64));
    }
    validate_export(bytes)?;
    create_snapshot(bytes)
}

pub(crate) async fn with_snapshot<T, F, Fut>(path: &Path, consume: F) -> Result<T, ImportError>
where
    F: FnOnce(PathBuf) -> Fut,
    Fut: std::future::Future<Output = T>,
{
    let snapshot = prepare_path(path)?;
    let path = snapshot.path().to_path_buf();
    let out = consume(path).await;
    snapshot.cleanup();
    Ok(out)
}

// The blocking reader owns the snapshot, a receipt count and a permit share
// from before it is queued, so a retired handle cannot call the work finished
// while the SDK reader is still waiting to run or running.
pub(crate) async fn with_snapshot_reader<T, F>(
    path: &Path,
    receipt: &Arc<ImportReceipt>,
    permit: &ImportPermit,
    read: F,
) -> Result<Result<T, String>, ImportError>
where
    F: FnOnce(&Path) -> Result<T, String> + Send + 'static,
    T: Send + 'static,
{
    let snapshot = prepare_path(path)?;
    let file = snapshot.path().to_path_buf();
    // Keep these as one capture: even a never-started job must release the
    // snapshot and permit before marking its reader complete.
    let ownership = (snapshot.into_owner(), permit.share(), receipt.begin_blocking());
    let joined = tokio::task::spawn_blocking(move || {
        let ownership = ownership;
        test_reader_gate::enter_if_enabled(&file);
        let outcome = read(&file);
        drop(ownership);
        outcome
    })
    .await;
    Ok(joined.unwrap_or_else(|err| Err(err.to_string())))
}

pub(crate) fn validate_export(bytes: &[u8]) -> Result<u32, ImportError> {
    let text = std::str::from_utf8(bytes).map_err(|_| ImportError::Malformed("not UTF-8"))?;
    let trimmed = text.trim();
    let mut lines = trimmed.lines().map(|line| line.trim_end_matches('\r'));
    if lines.next() != Some(ARMOR_BEGIN) {
        return Err(ImportError::Malformed("missing begin armor"));
    }
    let rest: Vec<&str> = lines.collect();
    let Some((last, body)) = rest.split_last() else {
        return Err(ImportError::Malformed("missing end armor"));
    };
    if *last != ARMOR_END {
        return Err(ImportError::Malformed("missing end armor"));
    }
    let mut payload = String::new();
    for line in body {
        if line.starts_with(ARMOR_BEGIN) || line.starts_with(ARMOR_END) {
            return Err(ImportError::Malformed("nested armor"));
        }
        payload.push_str(line);
    }
    let decoded = BASE64
        .decode(payload.as_bytes())
        .map_err(|_| ImportError::Malformed("base64"))?;
    if decoded.len() < FIXED_BYTES {
        return Err(ImportError::Malformed("truncated header or MAC"));
    }
    if decoded[0] != SUPPORTED_VERSION {
        return Err(ImportError::UnsupportedVersion(decoded[0]));
    }
    let rounds = u32::from_be_bytes(
        decoded[ROUNDS_OFFSET..ROUNDS_OFFSET + 4]
            .try_into()
            .expect("fixed rounds slice"),
    );
    if rounds == 0 || rounds > MAX_WORK_FACTOR {
        return Err(ImportError::UnsupportedWorkFactor(rounds));
    }
    if decoded.len() == FIXED_BYTES {
        return Err(ImportError::Malformed("empty ciphertext"));
    }
    Ok(rounds)
}

fn create_snapshot(bytes: &[u8]) -> Result<EncryptedSnapshot, ImportError> {
    let dir = staging_dir().map_err(|err| ImportError::Read(err.to_string()))?;
    let file = dir.join("room-keys.txt");
    let written = write_private(&file, bytes);
    if let Err(err) = written {
        let _ = std::fs::remove_dir_all(&dir);
        return Err(ImportError::Read(err.to_string()));
    }
    Ok(EncryptedSnapshot { dir, file })
}

fn staging_dir() -> std::io::Result<PathBuf> {
    let base = std::env::temp_dir();
    let nanos = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|duration| duration.as_nanos())
        .unwrap_or(0);
    for _ in 0..16 {
        let serial = STAGING_SERIAL.fetch_add(1, Ordering::Relaxed);
        let dir = base.join(format!(
            "lightning-keyimport-{}-{nanos}-{serial}",
            std::process::id()
        ));
        match create_dir_mode(&dir) {
            Ok(()) => return Ok(dir),
            Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists => continue,
            Err(err) => return Err(err),
        }
    }
    Err(std::io::Error::new(
        std::io::ErrorKind::AlreadyExists,
        "no private staging directory available",
    ))
}

fn create_dir_mode(path: &Path) -> std::io::Result<()> {
    let mut builder = std::fs::DirBuilder::new();
    #[cfg(unix)]
    {
        use std::os::unix::fs::DirBuilderExt;
        builder.mode(0o700);
    }
    builder.create(path)
}

fn write_private(path: &Path, bytes: &[u8]) -> std::io::Result<()> {
    let mut options = std::fs::OpenOptions::new();
    options.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.mode(0o600);
    }
    let mut file = options.open(path)?;
    file.write_all(bytes)?;
    file.sync_all()?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o400))?;
    }
    Ok(())
}

// Test-only deterministic gate for a reader that outlasts a shutdown budget.
#[cfg(test)]
pub(crate) mod test_reader_gate {
    use std::path::{Path, PathBuf};
    use std::sync::atomic::{AtomicBool, Ordering};
    use std::sync::{Condvar, Mutex};
    use std::time::{Duration, Instant};

    static ENABLED: AtomicBool = AtomicBool::new(false);
    static ENTERED: AtomicBool = AtomicBool::new(false);
    static OPEN: AtomicBool = AtomicBool::new(false);
    static LOCK: Mutex<bool> = Mutex::new(false);
    static RELEASED: Condvar = Condvar::new();
    static SNAPSHOT: Mutex<Option<PathBuf>> = Mutex::new(None);

    pub(crate) fn reset() {
        ENABLED.store(false, Ordering::SeqCst);
        ENTERED.store(false, Ordering::SeqCst);
        OPEN.store(false, Ordering::SeqCst);
        *LOCK.lock().unwrap_or_else(|p| p.into_inner()) = false;
        *SNAPSHOT.lock().unwrap_or_else(|p| p.into_inner()) = None;
    }

    pub(crate) fn enable() {
        reset();
        ENABLED.store(true, Ordering::SeqCst);
    }

    pub(crate) fn release() {
        OPEN.store(true, Ordering::SeqCst);
        *LOCK.lock().unwrap_or_else(|p| p.into_inner()) = true;
        RELEASED.notify_all();
    }

    pub(crate) fn enter_if_enabled(path: &Path) {
        if !ENABLED.load(Ordering::SeqCst) {
            return;
        }
        *SNAPSHOT.lock().unwrap_or_else(|p| p.into_inner()) =
            Some(path.to_path_buf());
        ENTERED.store(true, Ordering::SeqCst);
        let mut open = LOCK.lock().unwrap_or_else(|p| p.into_inner());
        while !*open {
            open = RELEASED.wait(open).unwrap_or_else(|p| p.into_inner());
        }
    }

    pub(crate) fn entered_path() -> Option<PathBuf> {
        SNAPSHOT
            .lock()
            .ok()
            .and_then(|guard| guard.clone())
    }

    pub(crate) fn wait_entered(budget: Duration) -> bool {
        let deadline = Instant::now() + budget;
        while Instant::now() < deadline {
            if ENTERED.load(Ordering::SeqCst) {
                return true;
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        ENTERED.load(Ordering::SeqCst)
    }
}

#[cfg(not(test))]
pub(crate) mod test_reader_gate {
    use std::path::Path;

    #[inline(always)]
    pub(crate) fn enter_if_enabled(_path: &Path) {}
}

#[cfg(test)]
mod tests {
    use std::sync::atomic::AtomicUsize;

    use super::*;

    const PASSPHRASE: &str = "correct horse battery staple";
    const ELEMENT_EXPORT: &str = "\
-----BEGIN MEGOLM SESSION DATA-----
Af7mGhlzQ+eGvHu93u0YXd3D/+vYMs3E7gQqOhuCtkvGAAAAASH7pEdWvFyAP1JUisAcpEo
Xke2Q7Kr9hVl/SCc6jXBNeJCZcrUbUV4D/tRQIl3E9L4fOk928YI1J+3z96qiH0uE7hpsCI
CkHKwjPU+0XTzFdIk1X8H7sZ+MD/2Sg/q3y8rtUjz7uEj4GUTnb+9SCOTVmJsRfqgUpM1CU
bDLytHf1JkohY4tWEgpsCc67xdzgodjr12qYrfg/zNm3LGpxlrffJknw4rk5QFTj4kMbqbD
ZZgDTni+HxRTDGge2J620lMOiznvXX+H09Rwruqx5aJvvaaKd86jWRpiO2oSFqHn4u5ONl9
41uzm62Sj0eIm6ZbA9NQs87jQw4LxsejhZVL+NdjIg80zVSBTWhTdo0DTnbFSNP4ReOiz0U
XosOF8A5T8Vdx2nvA0GXltfcHKVKQYh/LJAkNQ7P9UYL4ae/5TtQZkhB1KxCLTRWqADCl53
uBMGpG53EMgY6G6K2DEIOkcv7sdXQF5WpemiSWZqJRWj+cjfs9BpCTbkp/rszWFl2TniWpR
RqIbT2jORlN4rTvdtF0F4z1pqP4qWyR3sLNTkXm9CFRzWADNG0RDZKxbCoo6RPvtaCTfaHo
SwfvzBS6CjfAG+FOugpV48o7+XetaUUPZ6/tZSPhCdeV8eP9q5r0QwWeXFogzoNzWt4HYx9
MdXxzD+f0mtg5gzehrrEEARwI2bCvPpHxlt/Na9oW/GBpkjwR1LSKgg4CtpRyWngPjdEKpZ
GYW19pdjg0qdXNk/eqZsQTsNWVo6A
-----END MEGOLM SESSION DATA-----";

    struct Scratch(PathBuf);

    impl Scratch {
        fn new(tag: &str) -> Self {
            let nanos = std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos();
            let dir = std::env::temp_dir().join(format!(
                "lightning-keyimport-{tag}-{}-{nanos}",
                std::process::id()
            ));
            std::fs::create_dir_all(&dir).expect("scratch dir");
            Scratch(dir)
        }

        fn write(&self, name: &str, contents: &[u8]) -> PathBuf {
            let path = self.0.join(name);
            std::fs::write(&path, contents).expect("fixture");
            path
        }
    }

    impl Drop for Scratch {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }

    fn payload(version: u8, rounds: u32, ciphertext: &[u8]) -> Vec<u8> {
        let mut out = Vec::new();
        out.push(version);
        out.extend([0x11u8; 16]);
        out.extend([0x22u8; 16]);
        out.extend(rounds.to_be_bytes());
        out.extend(ciphertext);
        out.extend([0x33u8; 32]);
        out
    }

    fn armored(payload: &[u8]) -> String {
        format!(
            "{ARMOR_BEGIN}\n{}\n{ARMOR_END}",
            base64::engine::general_purpose::STANDARD_NO_PAD.encode(payload)
        )
    }

    fn permit_lock() -> std::sync::MutexGuard<'static, ()> {
        crate::IMPORT_TEST_LOCK
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner())
    }

    #[test]
    fn the_reviewed_work_factor_range_is_admitted() {
        for rounds in [1, 500_000, 1_000_000] {
            let export = armored(&payload(1, rounds, b"ciphertext"));
            assert_eq!(validate_export(export.as_bytes()).unwrap(), rounds);
        }
    }

    #[test]
    fn zero_and_over_ceiling_work_factors_are_rejected() {
        for rounds in [0, 1_000_001, u32::MAX] {
            let export = armored(&payload(1, rounds, b"ciphertext"));
            assert_eq!(
                validate_export(export.as_bytes()),
                Err(ImportError::UnsupportedWorkFactor(rounds))
            );
        }
    }

    #[test]
    fn malformed_framing_and_versions_are_rejected() {
        assert!(matches!(
            validate_export(b"not an export"),
            Err(ImportError::Malformed(_))
        ));

        let mut nested = armored(&payload(1, 500_000, b"x"));
        nested = nested.replace(ARMOR_END, &format!("{ARMOR_BEGIN}\n{ARMOR_END}"));
        assert!(matches!(
            validate_export(nested.as_bytes()),
            Err(ImportError::Malformed(_))
        ));

        let bad_base64 = format!("{ARMOR_BEGIN}\n!!!!\n{ARMOR_END}");
        assert!(matches!(
            validate_export(bad_base64.as_bytes()),
            Err(ImportError::Malformed(_))
        ));

        let mut no_end = armored(&payload(1, 500_000, b"x"));
        no_end.truncate(no_end.len() - ARMOR_END.len());
        assert!(matches!(
            validate_export(no_end.as_bytes()),
            Err(ImportError::Malformed(_))
        ));

        let truncated = armored(&payload(1, 500_000, b""));
        assert!(matches!(
            validate_export(truncated.as_bytes()),
            Err(ImportError::Malformed(_))
        ));

        assert_eq!(
            validate_export(armored(&payload(2, 500_000, b"x")).as_bytes()),
            Err(ImportError::UnsupportedVersion(2))
        );
    }

    #[test]
    fn an_element_export_is_admitted() {
        assert_eq!(validate_export(ELEMENT_EXPORT.as_bytes()).unwrap(), 1);
    }

    #[test]
    fn a_file_over_the_size_cap_is_rejected_before_reading_it() {
        let scratch = Scratch::new("cap");
        let path = scratch.0.join("big.txt");
        let file = std::fs::File::create(&path).unwrap();
        file.set_len(MAX_KEY_EXPORT_BYTES + 1).unwrap();
        assert!(matches!(
            prepare_path(&path),
            Err(ImportError::TooLarge(size)) if size == MAX_KEY_EXPORT_BYTES + 1
        ));
    }

    #[test]
    fn a_directory_is_not_a_readable_export() {
        let scratch = Scratch::new("dir");
        assert!(matches!(
            prepare_path(&scratch.0),
            Err(ImportError::NotRegularFile)
        ));
    }

    #[cfg(unix)]
    #[test]
    fn the_snapshot_is_private_read_only_and_removed_only_on_cleanup() {
        use std::os::unix::fs::PermissionsExt;

        let scratch = Scratch::new("snapshot");
        let original = scratch.write(
            "keys.txt",
            armored(&payload(1, 500_000, b"ciphertext")).as_bytes(),
        );
        let expected = std::fs::read(&original).unwrap();
        let snapshot = prepare_path(&original).unwrap();
        let dir = snapshot.path().parent().unwrap().to_path_buf();
        assert_eq!(std::fs::read(snapshot.path()).unwrap(), expected);
        assert_eq!(
            std::fs::metadata(snapshot.path())
                .unwrap()
                .permissions()
                .mode()
                & 0o777,
            0o400
        );
        assert!(dir.exists());
        snapshot.cleanup();
        assert!(!dir.exists());
    }

    #[tokio::test]
    async fn replacing_the_original_after_preflight_cannot_change_the_consumed_bytes() {
        let scratch = Scratch::new("replace");
        let original = scratch.write(
            "keys.txt",
            armored(&payload(1, 500_000, b"original")).as_bytes(),
        );
        let expected = std::fs::read(&original).unwrap();
        let changed = original.clone();
        let observed = with_snapshot(&original, move |snapshot| async move {
            std::fs::write(&changed, "replaced after validation").unwrap();
            std::fs::read(snapshot).unwrap()
        })
        .await
        .unwrap();
        assert_eq!(observed, expected);
        assert_eq!(
            std::fs::read(&original).unwrap(),
            b"replaced after validation"
        );
    }

    #[tokio::test]
    async fn rejected_work_factors_never_reach_the_import_step() {
        let scratch = Scratch::new("spy");
        let path = scratch.write("keys.txt", armored(&payload(1, 1_000_001, b"x")).as_bytes());
        let calls = AtomicUsize::new(0);
        let outcome = with_snapshot(&path, |_| async {
            calls.fetch_add(1, Ordering::SeqCst);
        })
        .await;
        assert_eq!(outcome, Err(ImportError::UnsupportedWorkFactor(1_000_001)));
        assert_eq!(calls.load(Ordering::SeqCst), 0);
    }

    #[test]
    fn one_processwide_permit_admits_one_import_at_a_time() {
        let _lock = permit_lock();
        let first = try_acquire_import_permit().expect("first permit");
        assert!(try_acquire_import_permit().is_none());
        first.release();
        let second = try_acquire_import_permit().expect("second permit");
        assert!(try_acquire_import_permit().is_none());
        second.release();
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn a_cancelled_waiter_keeps_the_permit_and_snapshot_until_the_job_ends() {
        let _lock = permit_lock();
        let scratch = Scratch::new("cancel");
        let original = scratch.write("keys.txt", armored(&payload(1, 500_000, b"x")).as_bytes());
        let snapshot = prepare_path(&original).unwrap();
        let staging = snapshot.path().parent().unwrap().to_path_buf();
        let permit = try_acquire_import_permit().expect("permit");
        let (started_tx, started_rx) = tokio::sync::oneshot::channel::<()>();
        let (release_tx, release_rx) = tokio::sync::oneshot::channel::<()>();
        let worker = tokio::spawn(async move {
            let permit = permit;
            let snapshot = snapshot;
            let _ = started_tx.send(());
            let _ = release_rx.await;
            snapshot.cleanup();
            permit.release();
        });
        started_rx.await.expect("worker started");

        let waiter = tokio::spawn(async {
            let (_never_tx, never_rx) = tokio::sync::oneshot::channel::<()>();
            let _ = never_rx.await;
        });
        waiter.abort();
        let _ = waiter.await;

        assert!(try_acquire_import_permit().is_none());
        assert!(staging.exists(), "staging must outlive a cancelled waiter");

        release_tx.send(()).unwrap();
        worker.await.expect("worker");
        let after = try_acquire_import_permit().expect("permit after the job");
        after.release();
        assert!(!staging.exists());
    }
    use matrix_sdk::{
        authentication::matrix::MatrixSession,
        ruma::{
            events::AnyMessageLikeEventContent, room_id, serde::Raw, OwnedDeviceId, OwnedUserId,
        },
        store::RoomLoadSettings,
        Client, SessionMeta, SessionTokens,
    };
    use matrix_sdk_base::crypto::{
        types::events::room::encrypted::EncryptedEvent, DecryptionSettings, EncryptionSettings,
        TrustRequirement,
    };

    async fn client_on_store(store: &Path, device: &str) -> Client {
        let client = Client::builder()
            .homeserver_url("http://127.0.0.1:9")
            .sqlite_store(store, None)
            .build()
            .await
            .expect("client");
        let session = MatrixSession {
            meta: SessionMeta {
                user_id: OwnedUserId::try_from("@me:example.org").expect("user id"),
                device_id: OwnedDeviceId::from(device),
            },
            tokens: SessionTokens {
                access_token: "test-token".to_owned(),
                refresh_token: None,
            },
        };
        client
            .matrix_auth()
            .restore_session(session, RoomLoadSettings::default())
            .await
            .expect("restore");
        client
    }

    async fn encrypted_message(
        client: &Client,
        room: &matrix_sdk::ruma::RoomId,
        body: &str,
    ) -> (Raw<EncryptedEvent>, String) {
        let machine = client.olm_machine_for_testing().await;
        let machine = machine.as_ref().expect("olm machine");
        machine
            .share_room_key(room, std::iter::empty(), EncryptionSettings::default())
            .await
            .expect("session created");
        let content: Raw<AnyMessageLikeEventContent> = Raw::from_json_string(
            serde_json::json!({ "msgtype": "m.text", "body": body }).to_string(),
        )
        .expect("content");
        let encrypted = machine
            .encrypt_room_event_raw(room, "m.room.message", &content)
            .await
            .expect("encrypted");
        let session_id = encrypted
            .encryption_info
            .session_id()
            .expect("megolm session id")
            .to_owned();
        let event = serde_json::json!({
            "type": "m.room.encrypted",
            "event_id": "$exported:example.org",
            "sender": "@me:example.org",
            "origin_server_ts": 1_700_000_000_000u64,
            "room_id": room.as_str(),
            "content": encrypted.content,
        });
        (
            Raw::from_json_string(event.to_string()).expect("event"),
            session_id,
        )
    }

    fn decryption_settings() -> DecryptionSettings {
        DecryptionSettings {
            sender_device_trust_requirement: TrustRequirement::Untrusted,
        }
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn a_500000_round_sdk_export_imports_through_the_snapshot_unchanged() {
        let scratch = Scratch::new("roundtrip");
        let room = room_id!("!keys:example.org");
        let source = client_on_store(&scratch.0.join("source"), "SOURCE").await;
        let (event, session_id) = encrypted_message(&source, room, "kept secret").await;
        let file = scratch.0.join("keys.txt");
        source
            .encryption()
            .export_room_keys(file.clone(), PASSPHRASE, |_| true)
            .await
            .expect("export");
        assert_eq!(
            validate_export(&std::fs::read(&file).unwrap()).unwrap(),
            500_000
        );

        let target = client_on_store(&scratch.0.join("target"), "TARGET").await;
        let wrong = prepare_path(&file).unwrap();
        assert!(target
            .encryption()
            .import_room_keys(wrong.path().to_path_buf(), "wrong")
            .await
            .is_err());
        wrong.cleanup();

        let _lock = permit_lock();
        let receipt = ImportReceipt::new();
        let permit = try_acquire_import_permit().expect("permit");
        let keys = with_snapshot_reader(
            &file,
            &receipt,
            &permit,
            |snapshot| {
                let file = std::fs::File::open(snapshot)
                    .map_err(|err| err.to_string())?;
                matrix_sdk_base::crypto::decrypt_room_key_export(file, PASSPHRASE)
                    .map_err(|err| err.to_string())
            },
        )
        .await
        .expect("preflight")
        .expect("decrypt");
        let machine = target.olm_machine_for_testing().await;
        let machine = machine.as_ref().expect("olm machine");
        let import = machine
            .store()
            .import_exported_room_keys(keys, |_, _| {})
            .await
            .expect("import");
        permit.release();
        assert_eq!((import.imported_count, import.total_count), (1, 1));
        let sessions: Vec<String> = import
            .keys
            .get(room)
            .map(|by_sender| by_sender.values().flatten().cloned().collect())
            .unwrap_or_default();
        assert_eq!(sessions, vec![session_id]);

        let machine = target.olm_machine_for_testing().await;
        let machine = machine.as_ref().expect("olm machine");
        let decrypted = machine
            .decrypt_room_event(&event, room, &decryption_settings())
            .await
            .expect("decrypts after the import");
        assert!(decrypted
            .event
            .json()
            .get()
            .to_owned()
            .contains("kept secret"));
    }
}
