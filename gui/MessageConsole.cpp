/* 
* Copyright 2026 Forschungszentrum Jülich
*
* Licensed under the Apache License, Version 2.0 (the "License");
* you may not use this file except in compliance with the License.
* You may obtain a copy of the License at
*
*    https://www.apache.org/licenses/LICENSE-2.0
*
* Unless required by applicable law or agreed to in writing, software
* distributed under the License is distributed on an "AS IS" BASIS,
* WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
* See the License for the specific language governing permissions and
* limitations under the License.
*
*/

#include "MessageConsole.h"

#include "../core/Config.h"

#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMutex>
#include <QPushButton>
#include <QScrollBar>
#include <QTabWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <cstdio>

namespace {

constexpr int detailLimit = 2000;

struct Message {
    QtMsgType type;
    QString text;
    QDateTime timestamp = QDateTime::currentDateTime();
};

struct Capture {
    QMutex mutex;
    QList<Message> pending;
    int pendingDetails = 0;
    int droppedDebug = 0;
    int droppedVerbose = 0;
    bool debug = false;
    bool verbose = false;
    QtMessageHandler previous = nullptr;
};

Capture& capture()
{
    static Capture log;
    return log;
}

bool isDetail(QtMsgType type)
{
    return type == QtDebugMsg || type == QtInfoMsg;
}

void enqueue(Capture& log, QtMsgType type, const QString& text)
{
    if ((type == QtDebugMsg && !log.debug) || (type == QtInfoMsg && !log.verbose))
        return;
    if (isDetail(type)) {
        if (log.pendingDetails == detailLimit) {
            ++(type == QtDebugMsg ? log.droppedDebug : log.droppedVerbose);
            return;
        }
        ++log.pendingDetails;
    }
    log.pending.append({type, text});
}

void handleMessage(QtMsgType type, const QMessageLogContext& context, const QString& text)
{
    auto& log = capture();
    QtMessageHandler previous;
    {
        const QMutexLocker lock(&log.mutex);
        enqueue(log, type, text);
        previous = log.previous;
    }
    if (previous) {
        previous(type, context, text);
    } else {
        const QByteArray output = qFormatLogMessage(type, context, text).toLocal8Bit();
        if (!output.isEmpty())
            std::fprintf(stderr, "%s\n", output.constData());
    }
}

}

MessageConsole::MessageConsole(bool debug, bool verbose, QWidget* parent)
    : QDockWidget(tr("Messages"), parent)
{
    setObjectName("MessageConsole");
    setAllowedAreas(Qt::BottomDockWidgetArea);
    setFeatures(QDockWidget::DockWidgetClosable);

    setStyleSheet(QStringLiteral(
        "QDockWidget#MessageConsole::title { background-color: #405163; color: #ffffff; "
        "border-bottom: 1px solid #65778a; padding: 5px 8px; }"
        "QCheckBox::indicator { width: 15px; height: 15px; border: 1px solid #aebac7; "
        "border-radius: 3px; background-color: #222222; }"
        "QCheckBox::indicator:checked { background-color: #356ba4; "
        "image: url(:/icons/icons/check.svg); }"
        "QCheckBox::indicator:hover, QCheckBox::indicator:focus { border-color: #ffffff; }"));

    m_tabs = new QTabWidget(this);
    m_tabs->setObjectName("MessageTabs");
    const auto addTab = [this](const QString& name, const QString& listName, QCheckBox* capture = nullptr) {
        auto* page = new QWidget(m_tabs);
        auto* layout = new QVBoxLayout(page);
        auto* controls = new QHBoxLayout;
        if (capture)
            controls->addWidget(capture);
        controls->addStretch();
        auto* copy = new QPushButton(tr("Copy"), page);
        copy->setObjectName("CopyMessages");
        copy->setToolTip(tr("Copy all messages in this tab to the clipboard."));
        controls->addWidget(copy);
        auto* clear = new QPushButton(tr("Clear"), page);
        clear->setObjectName("ClearMessages");
        clear->setToolTip(tr("Clear all messages in this tab."));
        controls->addWidget(clear);
        layout->addLayout(controls);

        auto* messages = new QTreeWidget(page);
        messages->setObjectName(listName);
        messages->setRootIsDecorated(false);
        messages->setHeaderLabels({tr("Time"), tr("Message")});
        messages->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        layout->addWidget(messages);
        connect(copy, &QPushButton::clicked, this, [this, messages] { copyMessages(messages); });
        connect(clear, &QPushButton::clicked, this, [this, messages] { clearMessages(messages); });
        m_tabs->addTab(page, name);
        return messages;
    };

    m_warnings = addTab(tr("Warnings"), QStringLiteral("WarningMessages"));
    m_debug = new QCheckBox(tr("Record debug messages"), m_tabs);
    m_debug->setChecked(debug);
    m_debugMessages = addTab(tr("Debug"), QStringLiteral("DebugMessages"), m_debug);
    m_verbose = new QCheckBox(tr("Record info and status messages"), m_tabs);
    m_verbose->setChecked(verbose);
    m_verboseMessages = addTab(tr("Verbose"), QStringLiteral("VerboseMessages"), m_verbose);
    setWidget(m_tabs);

    connect(m_debug, &QCheckBox::toggled, this, &MessageConsole::updateCapture);
    connect(m_verbose, &QCheckBox::toggled, this, &MessageConsole::updateCapture);
    connect(m_tabs, &QTabWidget::currentChanged, this, &MessageConsole::markVisibleWarningsRead);
    connect(this, &QDockWidget::visibilityChanged, this, &MessageConsole::markVisibleWarningsRead);
    updateCapture();
    auto* refresh = new QTimer(this);
    connect(refresh, &QTimer::timeout, this, &MessageConsole::appendMessages);
    refresh->start(150);
}

void MessageConsole::toggleFromStatusBar()
{
    appendMessages();
    if (m_unreadWarningCount > 0 && !warningsAreVisible()) {
        m_tabs->setCurrentIndex(0);
        show();
        return;
    }
    setVisible(!isVisible());
}

bool MessageConsole::warningsAreVisible() const
{
    return isVisible() && m_tabs->currentIndex() == 0;
}

void MessageConsole::markVisibleWarningsRead()
{
    if (warningsAreVisible())
        resetUnreadWarningCount();
}

void MessageConsole::resetUnreadWarningCount()
{
    if (m_unreadWarningCount == 0)
        return;
    m_unreadWarningCount = 0;
    emit warningCountChanged(0);
}

void MessageConsole::startCapture()
{
    auto& log = capture();
    const QMutexLocker lock(&log.mutex);
    log.previous = qInstallMessageHandler(handleMessage);
}

void MessageConsole::stopCapture()
{
    auto& log = capture();
    const QMutexLocker lock(&log.mutex);
    qInstallMessageHandler(log.previous);
}

void MessageConsole::recordStatus(const QString& message, bool error)
{
    auto& log = capture();
    const QMutexLocker lock(&log.mutex);
    enqueue(log, error ? QtCriticalMsg : QtInfoMsg, message);
}

void MessageConsole::updateCapture()
{
    auto& log = capture();
    const bool debug = m_debug->isChecked();
    const bool verbose = m_verbose->isChecked();
    {
        const QMutexLocker lock(&log.mutex);
        log.debug = debug;
        log.verbose = verbose;
    }
    EditorStyle::instance().setConsoleDebugEnabled(debug);
}

void MessageConsole::copyMessages(QTreeWidget* list)
{
    appendMessages();
    QStringList lines;
    for (int i = 0; i < list->topLevelItemCount(); ++i) {
        const auto* item = list->topLevelItem(i);
        lines.append(item->text(0) + QStringLiteral("  ") + item->text(1));
    }
    if (!lines.isEmpty())
        QGuiApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
}

void MessageConsole::clearMessages(QTreeWidget* list)
{
    appendMessages();
    if (list != m_warnings)
        m_detailRows.removeIf([list](const QTreeWidgetItem* item) { return item->treeWidget() == list; });
    list->clear();
    if (list == m_warnings)
        resetUnreadWarningCount();
}

void MessageConsole::appendMessages()
{
    QList<Message> pending;
    int droppedDebug;
    int droppedVerbose;
    {
        auto& log = capture();
        const QMutexLocker lock(&log.mutex);
        pending.swap(log.pending);
        log.pendingDetails = 0;
        droppedDebug = log.droppedDebug;
        droppedVerbose = log.droppedVerbose;
        log.droppedDebug = 0;
        log.droppedVerbose = 0;
    }
    if (droppedDebug > 0)
        pending.append({QtDebugMsg, tr("Some debug messages were omitted (%1).").arg(droppedDebug)});
    if (droppedVerbose > 0)
        pending.append({QtInfoMsg, tr("Some info messages were omitted (%1).").arg(droppedVerbose)});
    if (pending.isEmpty())
        return;

    QTreeWidget* follow = nullptr;
    for (auto* messages : {m_warnings, m_debugMessages, m_verboseMessages}) {
        auto* scrollBar = messages->verticalScrollBar();
        if (messages->isVisible() && scrollBar->value() == scrollBar->maximum())
            follow = messages;
    }

    const int previousWarningCount = m_unreadWarningCount;
    const bool countNewWarnings = !warningsAreVisible();
    for (const auto& message : pending) {
        const bool detail = isDetail(message.type);
        QTreeWidget* list = m_warnings;
        if (detail)
            list = message.type == QtDebugMsg ? m_debugMessages : m_verboseMessages;
        else if (countNewWarnings)
            ++m_unreadWarningCount;
        const QString timestamp = message.timestamp.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz ttt"));
        auto* item = new QTreeWidgetItem(list, {timestamp, message.text});
        const QString tooltip = message.text.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"));
        item->setToolTip(1, QStringLiteral("<qt>%1</qt>").arg(tooltip));
        if (detail) {
            m_detailRows.enqueue(item);
            if (m_detailRows.size() > detailLimit)
                delete m_detailRows.dequeue();
        }
    }
    if (previousWarningCount != m_unreadWarningCount)
        emit warningCountChanged(m_unreadWarningCount);
    if (follow)
        follow->scrollToBottom();
}
