#pragma once

#include "app/WorkspaceSet.h"

#include <QAbstractListModel>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QtQmlIntegration/qqmlintegration.h>

#include <functional>

using lightning::WorkspaceSet;

class ConversationPane;
class MatrixClient;
class SettingsManager;

// Owns the panes of the active workspace: their order, focus, visibility and
// the reference-counted backend views they hold. Extra panes are created and
// destroyed with the workspace; the primary pane is never destroyed.
class PaneManager : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("PaneManager is exposed via app.panes")
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(QString focusedPaneId READ focusedPaneId NOTIFY focusedPaneChanged)

public:
    enum Roles {
        PaneRole = Qt::UserRole + 1,
        PaneIdRole,
        SizeRole,
        FocusedRole,
        RenderedRole,
    };
    Q_ENUM(Roles)

    enum class OpenLimit { None, Backend, Count };

    explicit PaneManager(QObject *parent = nullptr);
    ~PaneManager() override;

    using PaneFactory = std::function<ConversationPane *(const QString &paneId)>;

    void setPrimaryPane(ConversationPane *pane);
    void setPaneFactory(PaneFactory factory);
    void setClient(MatrixClient *client);
    void setSettings(SettingsManager *settings);
    void setReturnModeProvider(std::function<int()> provider);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    ConversationPane *focusedPane() const;
    QString focusedPaneId() const;
    ConversationPane *paneForId(const QString &paneId) const;
    ConversationPane *paneForRoom(const QString &roomId) const;
    QString paneIdForRoom(const QString &roomId) const;
    QList<ConversationPane *> panes() const;
    bool isPaneVisible(const QString &paneId) const;
    bool isRendered(const QString &paneId) const;
    bool paneAtLatest(const QString &paneId) const;
    bool paneHydrating(const QString &paneId) const;
    int visiblePaneCount() const;
    QStringList openRoomViewsForTest() const;
    QStringList targetRoomIds() const;
    QStringList visibleRoomsAtLatest() const;

    void applyWorkspace(const WorkspaceSet::Workspace &workspace);
    bool focusPane(const QString &paneId);
    void setPaneTarget(const QString &paneId, const QString &room,
                       const QString &threadRoot);
    void setThreadPanel(const QString &paneId, const QString &root, bool open);
    void setRenderedPanes(const QStringList &paneIds);
    void setMainScreenShown(bool shown);
    void setPaneAtLatest(const QString &paneId, bool atLatest);
    void setPaneHydrating(const QString &paneId, bool hydrating);

    OpenLimit openLimit() const;
    bool canOpenPane() const;
    QString paneLimitReason() const;

    void clearForAccountSwitch();

Q_SIGNALS:
    void countChanged();
    void focusedPaneChanged();

private:
    struct Entry {
        ConversationPane *pane = nullptr;
        QString id;
        double size = 1.0;
        bool rendered = true;
        bool visible = false;
        bool atLatest = false;
        bool hydrating = false;
        QString threadRoot;
    };

    void rebuildVisibility();
    void rebuildBackendViews();
    void syncThread(Entry &entry);
    void hideEntry(Entry &entry);
    void showEntry(Entry &entry);
    void releaseAllViews();
    int indexOfEntry(const QString &paneId) const;
    QString focusedRoom() const;

    QList<Entry> m_entries;
    ConversationPane *m_primary = nullptr;
    PaneFactory m_factory;
    MatrixClient *m_client = nullptr;
    SettingsManager *m_settings = nullptr;
    std::function<int()> m_returnMode;
    QString m_focusedId;
    QHash<QString, int> m_roomRefs;
    QSet<QString> m_openRooms;
    QString m_pendingSingleOpen;
    int m_lastVisibleCount = 0;
    bool m_everVisible = false;
    bool m_mainScreenShown = true;
};
