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

#pragma once

#include <QDockWidget>
#include <QQueue>

class QCheckBox;
class QTabWidget;
class QTreeWidget;
class QTreeWidgetItem;

class MessageConsole : public QDockWidget
{
    Q_OBJECT

public:
    explicit MessageConsole(bool debug, bool verbose, QWidget* parent = nullptr);

    void toggleFromStatusBar();

    static void startCapture();
    static void stopCapture();
    static void recordStatus(const QString& message, bool error);

signals:
    void warningCountChanged(int count);

private:
    void updateCapture();
    void appendMessages();
    bool warningsAreVisible() const;
    void markVisibleWarningsRead();
    void resetUnreadWarningCount();
    void copyMessages(QTreeWidget* list);
    void clearMessages(QTreeWidget* list);

    QTabWidget* m_tabs = nullptr;
    QCheckBox* m_debug = nullptr;
    QCheckBox* m_verbose = nullptr;
    QTreeWidget* m_warnings = nullptr;
    QTreeWidget* m_debugMessages = nullptr;
    QTreeWidget* m_verboseMessages = nullptr;
    QQueue<QTreeWidgetItem*> m_detailRows;
    int m_unreadWarningCount = 0;
};
