#pragma once

#include <QByteArray>
#include <QtGlobal>

#include <functional>

namespace stalltrace {

bool enabled();

// LIGHTNING_GUI_STALL_DUMP=<seconds>: while the GUI thread is silent for that
// long, or anonymous memory grows by LIGHTNING_GUI_STALL_DUMP_RSS_MB within a
// minute, log the figures and call the interrupt hooks (app/GuiStallDump.h
// registers one per QML engine). Unset: no thread and no timer.
bool dumpEnabled();
int dumpCount();
// True while the heartbeat and watchdog thread exist.
bool running();
// True from the interrupt until the hooks are released again.
bool interrupting();
// True when the current interrupt is for a stall: the hook may release it on the GUI thread's first event-loop turn.
// The memory trigger keeps its hold, because a loop that returns to the event loop each pass must stay aborted.
bool releaseOnGuiTurn();
// Hooks run on the watchdog thread with its mutex held; remove a hook before
// what it points at is destroyed.
void addInterruptHook(const void *key, std::function<void(bool)> hook);
void removeInterruptHook(const void *key);

void install(int thresholdMsOverride = -1);

void shutdown();

int stallCount();
qint64 lastStallMs();
// The longest stall since the last reset, for tests that bound a stall by length.
qint64 maxStallMs();
void resetMaxStall();
QByteArray lastStallCategory();

// Counts heavy work by category only when it runs on the application's
// thread, so tests can assert where it ran; always on and cheap (one call per
// operation). `bytes` is what the operation read, decoded or wrote.
void noteGuiWork(const char *category, qint64 bytes);
int guiWorkCalls(const char *category);
qint64 guiWorkBytes(const char *category);
void resetGuiWork();

// RAII category marker for heavy GUI-thread sections; the innermost active one
// is logged with a stall. Inert off the GUI thread. The argument must be a
// string literal (it is stored, not copied).
class Scope
{
public:
    explicit Scope(const char *category);
    ~Scope();
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;

private:
    const char *m_previous = nullptr;
    bool m_active = false;
};

}
