/******************************************************************************
 * The MIT License (MIT)
 *
 * Copyright (c) 2015-2026 Baldur Karlsson
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 ******************************************************************************/

#include "MainWindow.h"
#include <QDesktopServices>
#include <QDirIterator>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPixmapCache>
#include <QProcess>
#include <QProgressBar>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScreen>
#include <QShortcut>
#include <QTabBar>
#include <QToolButton>
#include <QToolTip>
#include <QVersionNumber>
#include <QWindow>
#include "Code/BreadVersion.h"
#include "Code/CaptureContext.h"
#include "Code/QRDUtils.h"
#include "Code/Resources.h"
#include "Code/pyrenderdoc/PythonContext.h"
#include "Code/qprocessinfo.h"
#if defined(Q_OS_WIN32)
#include <windows.h>
#endif
#include "Widgets/Extended/RDLabel.h"
#include "Widgets/Extended/RDMenu.h"
#include "Widgets/Extended/RDToolButton.h"
#include "Widgets/ReplayOptionsSelector.h"
#include "Windows/AI/AIAssistant.h"
#include "Windows/ApiMonitorWindow.h"
#include "Windows/BookmarksView.h"
#include "Windows/Dialogs/AboutDialog.h"
#include "Windows/Dialogs/CaptureDialog.h"
#include "Windows/Dialogs/CrashDialog.h"
#include "Windows/Dialogs/ExtensionManager.h"
#include "Windows/Dialogs/LiveCapture.h"
#include "Windows/Dialogs/RemoteManager.h"
#include "Windows/Dialogs/SettingsDialog.h"
#include "Windows/Dialogs/SuggestRemoteDialog.h"
#include "Windows/Dialogs/TipsDialog.h"
#include "Windows/Dialogs/UpdateDialog.h"
#include "toolwindowmanager/ToolWindowManagerArea.h"
#include "ui_MainWindow.h"
#include "version.h"

#define JSON_ID "rdocLayoutData"
#define JSON_VER 1

static QWidget *CreateFrameRenderFlowPlaceholder()
{
  // The first-party Python integration starts after native layout restoration. Keep its dock
  // position and selected-tab index intact until the real panel populates this same widget.
  QWidget *panel = new QWidget();
  // i18n-ignore: stable first-party dock identity and lifecycle properties.
  panel->setObjectName(lit("breadFrameRenderFlow"));
  panel->setProperty("breadFrameFlowPlaceholder", true);
  panel->setProperty("breadPreserveOnLayoutRestore", true);
  panel->setWindowTitle(
      QCoreApplication::translate("ReplayLabProjects", "Frame Rendering Flow"));
  panel->setWindowIcon(QIcon(lit(":/logo.svg")));    // i18n-ignore: application icon resource path
  return panel;
}

NetworkWorker::NetworkWorker() : QObject(NULL)
{
}

NetworkWorker::~NetworkWorker()
{
}

void NetworkWorker::get(QUrl url)
{
  if(manager == NULL)
    manager = new QNetworkAccessManager(this);

  // create the request
  QNetworkReply *req = manager->get(QNetworkRequest(url));

  // connect up error and finished slots on *this* thread, and in the lambda emit signals to
  // cross-thread back onto the UI thread.
  QObject::connect(req, OverloadedSlot<QNetworkReply::NetworkError>::of(&QNetworkReply::error),
                   [this, req](QNetworkReply::NetworkError) {
                     emit requestFailed(req->url(), req->errorString());
                   });

  QObject::connect(req, &QNetworkReply::finished, [this, req]() {
    if(req->error() != QNetworkReply::NoError)
    {
      emit requestFailed(req->url(), req->errorString());
      return;
    }

    QByteArray replyData = req->readAll();

    emit requestCompleted(req->url(), replyData);
  });
}

void MainWindow::MakeNetworkRequest(QUrl url, std::function<void(QByteArray)> success,
                                    std::function<void(QString)> failure)
{
  m_NetworkCompleteCallbacks[url] = success;
  if(failure)
    m_NetworkFailCallbacks[url] = failure;

  // fire over onto the network thread
  emit networkRequestGet(url);
}

MainWindow::MainWindow(ICaptureContext &ctx) : QMainWindow(NULL), ui(new Ui::MainWindow), m_Ctx(ctx)
{
  ui->setupUi(this);

  // Clean up any leftover monitor script from a previous session (crash, etc.)
  QFile::remove(QDir::temp().filePath(lit("rdcmonitor_pending.py")));

  setProperty("ICaptureContext", QVariant::fromValue((void *)&ctx));

#if defined(Q_OS_WIN32)
  // remove inject menu item when it's not enabled in the settings
  if(!ctx.Config().AllowProcessInject)
    ui->menu_File->removeAction(ui->action_Inject_into_Process);
#else
  // process injection is not supported on non-Windows, so remove the menu item rather than disable
  // it without a clear way to communicate that it is never supported
  ui->menu_File->removeAction(ui->action_Inject_into_Process);
#endif

  QToolTip::setPalette(palette());

  qApp->installEventFilter(this);

  setAcceptDrops(true);

  QObject::connect(ui->menu_Tools, &QMenu::aboutToShow, this, &MainWindow::updateToolsMenuOptions);

  ui->menu_Load_Layout->addSeparator();
  ui->menu_Load_Layout->addAction(tr("Restore Factory Layout"), this,
                                  &MainWindow::ResetFactoryLayout);

  QObject::connect(ui->action_Load_Default_Layout, &QAction::triggered, this,
                   &MainWindow::loadLayout_triggered);
  QObject::connect(ui->action_Load_Layout_1, &QAction::triggered, this,
                   &MainWindow::loadLayout_triggered);
  QObject::connect(ui->action_Load_Layout_2, &QAction::triggered, this,
                   &MainWindow::loadLayout_triggered);
  QObject::connect(ui->action_Load_Layout_3, &QAction::triggered, this,
                   &MainWindow::loadLayout_triggered);
  QObject::connect(ui->action_Load_Layout_4, &QAction::triggered, this,
                   &MainWindow::loadLayout_triggered);
  QObject::connect(ui->action_Load_Layout_5, &QAction::triggered, this,
                   &MainWindow::loadLayout_triggered);
  QObject::connect(ui->action_Load_Layout_6, &QAction::triggered, this,
                   &MainWindow::loadLayout_triggered);

  QObject::connect(ui->action_Save_Default_Layout, &QAction::triggered, this,
                   &MainWindow::saveLayout_triggered);
  QObject::connect(ui->action_Save_Layout_1, &QAction::triggered, this,
                   &MainWindow::saveLayout_triggered);
  QObject::connect(ui->action_Save_Layout_2, &QAction::triggered, this,
                   &MainWindow::saveLayout_triggered);
  QObject::connect(ui->action_Save_Layout_3, &QAction::triggered, this,
                   &MainWindow::saveLayout_triggered);
  QObject::connect(ui->action_Save_Layout_4, &QAction::triggered, this,
                   &MainWindow::saveLayout_triggered);
  QObject::connect(ui->action_Save_Layout_5, &QAction::triggered, this,
                   &MainWindow::saveLayout_triggered);
  QObject::connect(ui->action_Save_Layout_6, &QAction::triggered, this,
                   &MainWindow::saveLayout_triggered);

  QObject::connect(ui->action_Launch_Application_Window, &QAction::triggered, this,
                   &MainWindow::on_action_Launch_Application_triggered);

  QObject::connect(ui->action_Clear_Capture_Files_History, &QAction::triggered, this,
                   &MainWindow::ClearRecentCaptureFiles);
  QObject::connect(ui->action_Clear_Capture_Settings_History, &QAction::triggered, this,
                   &MainWindow::ClearRecentCaptureSettings);

  contextChooserMenu = new RDMenu(this);

  FillRemotesMenu(contextChooserMenu, true);

  contextChooser = new QToolButton(this);
  contextChooser->setText(tr("Replay Context: %1").arg(tr("Local")));
  contextChooser->setIcon(Icons::house());
  contextChooser->setAutoRaise(true);
  contextChooser->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  contextChooser->setPopupMode(QToolButton::InstantPopup);
  contextChooser->setMenu(contextChooserMenu);
  contextChooser->setContextMenuPolicy(Qt::DefaultContextMenu);
  QObject::connect(contextChooserMenu, &QMenu::aboutToShow, this,
                   &MainWindow::contextChooser_menuShowing);
  QObject::connect(contextChooserMenu, &RDMenu::keyPress, [this](QKeyEvent *ev) {
    QList<QAction *> actions = contextChooserMenu->actions();
    if(ev->key() == Qt::Key_L)
    {
      actions.last()->trigger();
      contextChooserMenu->close();
    }
    else if(ev->key() >= Qt::Key_1 && ev->key() <= Qt::Key_9)
    {
      int idx = ev->key() - Qt::Key_1;
      if(idx < actions.size())
        actions[idx]->trigger();
      contextChooserMenu->close();
    }
  });

  ui->statusBar->addWidget(contextChooser);

  statusIcon = new RDLabel(this);
  ui->statusBar->addWidget(statusIcon);

  statusText = new RDLabel(this);
  ui->statusBar->addWidget(statusText);

  statusProgress = new QProgressBar(this);
  ui->statusBar->addWidget(statusProgress);

  statusProgress->setVisible(false);
  statusProgress->setMinimumSize(QSize(200, 0));
  statusProgress->setMinimum(0);
  statusProgress->setMaximum(1000);

  statusIcon->setText(QString());
  statusIcon->setPixmap(QPixmap());
  statusText->setText(QString());

  QObject::connect(statusIcon, &RDLabel::doubleClicked, this, &MainWindow::statusDoubleClicked);
  QObject::connect(statusText, &RDLabel::doubleClicked, this, &MainWindow::statusDoubleClicked);

  extensionStatus = new RDToolButton(this);
  extensionStatus->setAutoRaise(true);
  extensionStatus->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  ui->statusBar->addWidget(extensionStatus);

  extensionStatus->setIcon(Icons::plugin());
  extensionStatus->setVisible(false);

  extensionReload = new RDToolButton(this);
  extensionReload->setAutoRaise(true);
  extensionReload->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  ui->statusBar->addWidget(extensionReload);

  extensionReload->setIcon(Icons::update());
  extensionReload->setText(tr("Reload changed extensions"));
  extensionReload->setVisible(false);

  QObject::connect(extensionStatus, &RDToolButton::clicked, this,
                   &MainWindow::on_action_Manage_Extensions_triggered);
  QObject::connect(extensionReload, &RDToolButton::clicked, [this]() {
    rdcarray<ExtensionMetadata> exts = m_Ctx.Extensions().GetInstalledExtensions();
    for(const ExtensionMetadata &m : exts)
      if(m.hasChanges || m.failedLoad)
        m_Ctx.Extensions().LoadExtension(m.package);
  });
  QObject::connect(PythonContext::GetExtensionContext(), &PythonContext::extensionLoaded, this,
                   &MainWindow::PythonStatusUpdate);

  QTimer *pyStatusTimer = new QTimer(this);
  QObject::connect(pyStatusTimer, &QTimer::timeout, this, &MainWindow::PythonStatusUpdate);

  pyStatusTimer->setSingleShot(false);
  pyStatusTimer->setInterval(500);
  pyStatusTimer->start();

  QObject::connect(&m_MessageTick, &QTimer::timeout, this, &MainWindow::messageCheck);
  m_MessageTick.setSingleShot(false);
  m_MessageTick.setInterval(175);
  m_MessageTick.start();

  QTimer *vkconfigCheckTimer = new QTimer(this);
  QObject::connect(vkconfigCheckTimer, &QTimer::timeout, [vkconfigCheckTimer]() {
    QString homePath = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);

    // for some reason these paths have changed a lot so we have to check them all :(
    const QString basePaths[] = {
#if defined(Q_OS_WIN32)
      lit("/AppData/Local/LunarG/vkconfig/override/"),
      lit("/AppData/Local/LunarG/vulkan/"),
#else
      lit("/.local/share/vulkan/implicit_layer.d/"),
      lit("/.local/share/vulkan/loader_settings.d/"),
#endif
    };

    const QString filenames[] = {
        lit("VkLayerOverride.json"),
        lit("VkLayer_Override.json"),
        lit("VkLayer_override.json"),
        lit("vk_loader_settings.json"),
    };

    for(const QString &path : basePaths)
    {
      for(const QString &fn : filenames)
      {
        QFileInfo vkconfigcheck(homePath + path + fn);

        if(vkconfigcheck.exists() && vkconfigcheck.isFile())
        {
          RDDialog::warning(
              NULL, tr("vkconfig detected - possible incompatibility"),
              tr("Configuration from 'vkconfig' tool detected.\n\n"
                 "This program has caused problems in the past and it is\n"
                 "strongly recommended that you disable it while using RenderDoc.\n\n"
                 "If this program is not active check the path below for any leftover files:\n\n%1")
                  .arg(vkconfigcheck.absoluteFilePath()));

          qInfo() << "vkconfig detected and warned";
          vkconfigCheckTimer->stop();
          return;
        }
      }
    }
  });

  vkconfigCheckTimer->setSingleShot(false);
  vkconfigCheckTimer->setInterval(2500);
  vkconfigCheckTimer->start();

  m_RemoteProbeSemaphore.release();
  m_RemoteProbe = new LambdaThread([this]() {
    // fetch all device protocols to start them processing
    rdcarray<rdcstr> protocols;
    RENDERDOC_GetSupportedDeviceProtocols(&protocols);
    for(const rdcstr &p : protocols)
      RENDERDOC_GetDeviceProtocolController(p);

    while(m_RemoteProbeSemaphore.available())
    {
      // do a remoteProbe immediately to populate the device list on startup.
      remoteProbe();

      // allow any early-init replay host switches now that we've populated the device list
      m_RemoteInitialProbeReady.release();

      // do several small sleeps so we can respond quicker when we need to shut down
      for(int i = 0; i < 50; i++)
      {
        QThread::msleep(150);
        if(!m_RemoteProbeSemaphore.available())
          return;
      }
    }
  });
  m_RemoteProbe->setName(lit("Remote Probe"));
  m_RemoteProbe->start();

  SetTitle();

#if defined(RELEASE)
  ui->action_Send_Error_Report->setEnabled(true);
#else
  ui->action_Send_Error_Report->setEnabled(false);
#endif

  // only allow sending error reports if we have a valid git commit hash
  rdcstr hash = RENDERDOC_GetCommitHash();
  if(hash.length() != 40 || hash.find_first_not_of("0123456789abcdef") >= 0)
  {
    qInfo() << "Disabling error reports due to invalid commit hash";
    ui->action_Send_Error_Report->setEnabled(false);
  }

  m_NetWorker = new NetworkWorker;
  m_NetManagerThread = new LambdaThread([this]() {
    QEventLoop loop;
    loop.exec();
    delete m_NetWorker;
  });
  m_NetManagerThread->moveObjectToThread(m_NetWorker);
  m_NetManagerThread->selfDelete(true);
  m_NetManagerThread->start();
  m_NetManagerThread->thread()->setPriority(QThread::LowPriority);

  // set up cross-thread signal/slot connections
  QObject::connect(this, &MainWindow::networkRequestGet, m_NetWorker, &NetworkWorker::get,
                   Qt::QueuedConnection);
  QObject::connect(m_NetWorker, &NetworkWorker::requestFailed, this,
                   &MainWindow::networkRequestFailed, Qt::QueuedConnection);
  QObject::connect(m_NetWorker, &NetworkWorker::requestCompleted, this,
                   &MainWindow::networkRequestCompleted, Qt::QueuedConnection);

  updateAction = new QAction(this);
  updateAction->setText(tr("Update Available!"));
  updateAction->setIcon(Icons::update());

  QObject::connect(updateAction, &QAction::triggered, this, &MainWindow::updateAvailable_triggered);

#if !defined(Q_OS_WIN32)
  // update checks only happen on windows
  {
    QList<QAction *> actions = ui->menu_Help->actions();
    int idx = actions.indexOf(ui->action_Check_for_Updates);
    idx++;
    if(idx < actions.count() && actions[idx]->isSeparator())
      delete actions[idx];

    delete ui->action_Check_for_Updates;
    ui->action_Check_for_Updates = NULL;

    delete updateAction;
    updateAction = NULL;
  }
#endif

  if(updateAction)
  {
    ui->menuBar->addAction(updateAction);
    updateAction->setVisible(false);
  }

  PopulateRecentCaptureFiles();
  PopulateRecentCaptureSettings();
  PopulateReportedBugs();

  QTimer::singleShot(0, this, [this]() { CheckUpdates(); });

  rdcarray<BugReport> bugs = m_Ctx.Config().CrashReport_ReportedBugs;
  LambdaThread *bugupdate = new LambdaThread([this, bugs]() {
    QDateTime now = QDateTime::currentDateTimeUtc();

    // loop over all the bugs
    for(const BugReport &b : bugs)
    {
      // check bugs every two days
      qint64 diff = QDateTime(b.checkDate).secsTo(now);
      if(diff > 2 * 24 * 60 * 60)
      {
        // update the check date on the stored bug
        GUIInvoke::call(this, [this, b, now]() {
          for(BugReport &bug : m_Ctx.Config().CrashReport_ReportedBugs)
          {
            if(bug.reportId == b.reportId)
            {
              bug.checkDate = now;
              break;
            }
          }
          m_Ctx.Config().Save();

          // call out to the status-check to see when the bug report was last updated
          MakeNetworkRequest(QUrl(QString(b.URL()) + lit("/check")), [this, b](QByteArray replyData) {
            QString response = QString::fromUtf8(replyData);

            if(response.isEmpty())
              return;

            // only look at the first line of the response
            int idx = response.indexOf(QLatin1Char('\n'));

            if(idx > 0)
              response.truncate(idx);

            QDateTime update = QDateTime::fromString(response, lit("yyyy-MM-dd HH:mm:ss"));

            // if there's been an update since the last check, set unread
            if(update.isValid() && update > b.checkDate)
            {
              for(BugReport &bug : m_Ctx.Config().CrashReport_ReportedBugs)
              {
                if(bug.reportId == b.reportId)
                {
                  bug.unreadUpdates = true;
                  break;
                }
              }
              m_Ctx.Config().Save();
              PopulateReportedBugs();
            }
          });
        });
      }
    }
  });
  bugupdate->selfDelete(true);
  bugupdate->start();

  ui->toolWindowManager->setToolWindowCreateCallback([this](const QString &objectName) -> QWidget * {
    // i18n-ignore: stable first-party dock identity stored in layout files.
    if(objectName == lit("breadFrameRenderFlow"))
      return CreateFrameRenderFlowPlaceholder();
    return m_Ctx.CreateBuiltinWindow(objectName);
  });

  ui->action_Start_Replay_Loop->setEnabled(false);
  ui->action_Open_RGP_Profile->setEnabled(false);
  ui->action_Create_RGP_Profile->setEnabled(false);
  ui->action_Resolve_Symbols->setEnabled(false);
  ui->action_Resolve_Symbols->setText(tr("Resolve Symbols"));

  ui->action_Recompress_Capture->setEnabled(false);
  ui->action_EmbedExternalFiles->setEnabled(false);
  ui->action_RemoveExternalFiles->setEnabled(false);

#if defined(Q_OS_WIN32)
#define SELF_HOST_NAME "rdocself.dll"
#else
#define SELF_HOST_NAME "librdocself.so"
#endif

  if(RENDERDOC_CanSelfHostedCapture(SELF_HOST_NAME))
  {
    QAction *begin = new QAction(tr("Start Self-hosted Capture"), this);
    QAction *end = new QAction(tr("End Self-hosted Capture"), this);
    end->setEnabled(false);

    QObject::connect(begin, &QAction::triggered, [begin, end]() {
      begin->setEnabled(false);
      end->setEnabled(true);

      RENDERDOC_StartSelfHostCapture(SELF_HOST_NAME);
    });

    QObject::connect(end, &QAction::triggered, [begin, end]() {
      begin->setEnabled(true);
      end->setEnabled(false);

      RENDERDOC_EndSelfHostCapture(SELF_HOST_NAME);
    });

    ui->menu_Tools->addSeparator();
    ui->menu_Tools->addAction(begin);
    ui->menu_Tools->addAction(end);
  }

  m_Ctx.AddCaptureViewer(this);

  ui->action_Save_Capture_Inplace->setEnabled(false);
  ui->action_Save_Capture_As->setEnabled(false);
  ui->action_Close_Capture->setEnabled(false);
  ui->menu_Export_As->setEnabled(false);

  {
    ICaptureFile *tmp = RENDERDOC_OpenCaptureFile();
    rdcarray<CaptureFileFormat> formats = tmp->GetCaptureFileFormats();

    for(const CaptureFileFormat &fmt : formats)
    {
      if(fmt.extension == "rdc")
        continue;

      if(fmt.openSupported)
      {
        QAction *action = new QAction(fmt.name, this);

        QObject::connect(action, &QAction::triggered, [this, fmt]() { importCapture(fmt); });

        if(!fmt.description.isEmpty())
          action->setToolTip(fmt.description);

        ui->menu_Import_From->addAction(action);
      }

      if(fmt.convertSupported)
      {
        QAction *action = new QAction(fmt.name, this);

        QObject::connect(action, &QAction::triggered, [this, fmt]() { exportCapture(fmt); });

        if(!fmt.description.isEmpty())
          action->setToolTip(fmt.description);

        ui->menu_Export_As->addAction(action);
      }
    }

    tmp->Shutdown();
  }

  QList<QAction *> actions = ui->menuBar->actions();

  // register all the UI-designer created shortcut keys
  for(int i = 0; i < actions.count(); i++)
  {
    QAction *a = actions[i];

    QKeySequence ks = a->shortcut();
    if(!ks.isEmpty())
    {
      m_GlobalShortcutCallbacks[ks] = [a](QWidget *) {
        if(a->isEnabled())
          a->trigger();
      };
    }

    // recurse into submenus by appending to the end of the list.
    if(a->menu())
      actions.append(a->menu()->actions());
  }

  // hide the dummy extension markers. They shouldn't be visible, they're just there so the code can
  // easily find where to insert new extension menu items.
  ui->extension_dummy_File->setVisible(false);
  ui->extension_dummy_Window->setVisible(false);
  ui->extension_dummy_Tools->setVisible(false);
  ui->extension_dummy_Help->setVisible(false);

  RegisterShortcut("ALT+R", this, [this](QWidget *) { contextChooser->click(); });
}

MainWindow::~MainWindow()
{
  // HideOnClose tool windows have no QObject parent while hidden, so they are not reached by the
  // direct-child cleanup below. Explicitly destroy the native AI controller to stop it becoming an
  // orphan with a stale CaptureContext reference.
  CaptureContext &ctx = static_cast<CaptureContext &>(m_Ctx);
  if(ctx.HasAIAssistant())
  {
    QWidget *assistant = ctx.GetAIAssistant()->Widget();
    if(ui->toolWindowManager->toolWindows().contains(assistant))
      ui->toolWindowManager->forceCloseToolWindow(assistant);
    else
      delete assistant;
  }

  // close the network manager thread
  m_NetManagerThread->thread()->quit();

  m_Ctx.Replay().DisconnectFromRemoteServer();

  // explicitly delete our children here, so that the MainWindow is still alive while they are
  // closing.

  setUpdatesEnabled(false);
  qDeleteAll(findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly));

  m_RemoteProbeSemaphore.acquire();
  m_RemoteProbe->wait();
  m_RemoteProbe->deleteLater();
  delete ui;
}

QString MainWindow::GetLayoutPath(int layout)
{
  QString filename = lit("DefaultLayout.config");

  if(layout > 0)
    filename = lit("Layout%1.config").arg(layout);

  return ConfigFilePath(filename);
}

void MainWindow::on_action_Exit_triggered()
{
  this->close();
}

void MainWindow::on_action_Open_Capture_triggered()
{
  if(!PromptCloseCapture())
    return;

  QString filename = RDDialog::getOpenFileName(
      this, tr("Select file to open"), m_Ctx.Config().LastCaptureFilePath,
      tr("Capture Files (*.rdc);;Image Files (*.dds *.hdr *.exr *.bmp *.jpg "
         "*.jpeg *.png *.tga *.gif *.psd);;All Files (*)"));

  if(!filename.isEmpty())
    LoadFromFilename(filename, false);
}

void MainWindow::on_action_Open_Capture_with_Options_triggered()
{
  if(!PromptCloseCapture())
    return;

  ReplayOptionsSelector *replayOptions = new ReplayOptionsSelector(m_Ctx, true, this);

  QDialog *openWithOptions = new QDialog(this);
  openWithOptions->setWindowFlags(openWithOptions->windowFlags() & ~Qt::WindowContextHelpButtonHint);
  openWithOptions->setWindowIcon(windowIcon());
  openWithOptions->setWindowTitle(tr("Open Capture with Options"));
  openWithOptions->setSizeGripEnabled(false);
  openWithOptions->setModal(true);

  QVBoxLayout l;
  l.addWidget(replayOptions);
  l.setMargin(3);
  l.setSizeConstraint(QLayout::SetFixedSize);

  openWithOptions->setLayout(&l);

  QObject::connect(replayOptions, &ReplayOptionsSelector::canceled, openWithOptions,
                   &QDialog::reject);
  QObject::connect(replayOptions, &ReplayOptionsSelector::opened, openWithOptions, &QDialog::accept);

  if(RDDialog::show(openWithOptions) != QDialog::Accepted)
  {
    openWithOptions->deleteLater();
    return;
  }

  QString filename = replayOptions->filename();

  openWithOptions->deleteLater();

  if(filename.isEmpty())
    return;

  LoadCapture(filename, replayOptions->options(), false, true);
}

void MainWindow::importCapture(const CaptureFileFormat &fmt)
{
  if(!PromptCloseCapture())
    return;

  QString ext = fmt.extension;
  QString title = fmt.name;

  QString filename =
      RDDialog::getOpenFileName(this, tr("Select file to open"), QString(),
                                tr("%1 Files (*.%2);;All Files (*)").arg(title).arg(ext));

  if(!filename.isEmpty())
  {
    QString rdcfile = m_Ctx.TempCaptureFilename(lit("imported_") + ext);

    bool success = m_Ctx.ImportCapture(fmt, filename, rdcfile);

    if(success)
    {
      // open file as temporary, in case the user wants to save the imported rdc
      LoadFromFilename(rdcfile, true);
      takeCaptureOwnership();
    }
  }
}

void MainWindow::captureModified()
{
  // once the capture is modified, enable the save-in-place option. It might already have been
  // enabled if this capture was a temporary one
  if(m_Ctx.IsCaptureLoaded())
    ui->action_Save_Capture_Inplace->setEnabled(true);

  updateToolsMenuOptions();
}

void MainWindow::LoadFromFilename(const QString &filename, bool temporary)
{
  QFileInfo path(filename);
  QString ext = path.suffix().toLower();

  if(ext == lit("rdc"))
  {
    LoadCapture(filename, m_Ctx.Config().DefaultReplayOptions, temporary, true);
  }
  // i18n-ignore: Python script file extension.
  else if(ext == lit("py"))
  {
    m_Ctx.ShowPythonShell();
    m_Ctx.GetPythonShell()->LoadScriptFromFilename(filename);
  }
  else if(ext == lit("cap"))
  {
    OpenCaptureConfigFile(filename, false);
  }
  else if(ext == lit("exe"))
  {
    OpenCaptureConfigFile(filename, true);
  }
  else
  {
    // not a recognised filetype, see if we can load it anyway
    LoadCapture(filename, m_Ctx.Config().DefaultReplayOptions, temporary, true);
  }
}

void MainWindow::OnCaptureTrigger(const QString &exe, const QString &workingDir,
                                  const QString &cmdLine,
                                  const rdcarray<EnvironmentModification> &env, CaptureOptions opts,
                                  std::function<void(ICaptureConnection *)> callback)
{
  if(!PromptCloseCapture())
    return;

  ExecuteResult ret = {};

  LambdaThread *th = new LambdaThread([this, exe, workingDir, cmdLine, env, opts, callback, &ret]() {
    if(isUnshareableDeviceInUse())
    {
      RDDialog::warning(this, tr("RenderDoc is already capturing an app on this device"),
                        tr("A running app on this device is already being captured with RenderDoc. "
                           "First please close the app then try to launch again."),
                        QMessageBox::Ok);
      return;
    }

    QString capturefile = m_Ctx.TempCaptureFilename(QFileInfo(exe).baseName());

    ret = m_Ctx.Replay().ExecuteAndInject(exe, workingDir, cmdLine, env, capturefile, opts);
  });
  th->setName(lit("ExecuteAndInject"));
  th->start();
  // wait a few ms before popping up a progress bar
  th->wait(500);
  if(th->isRunning())
  {
    QString filename = QFileInfo(exe).fileName();
    ShowProgressDialog(this, tr("Launching %1, please wait...").arg(filename),
                       [th]() { return !th->isRunning(); });
  }
  th->deleteLater();

  if(ret.result.code == ResultCode::JDWPFailure)
  {
    RDDialog::critical(
        this, tr("Error connecting to debugger"),
        tr("<html>Error launching %1 for capture.\n\n"
           "Something went wrong connecting to the debugger on the Android device.\n\n"
           "This can happen if the package is not marked as debuggable, the device is not "
           "configured to allow app debugging, if the intent arguments are badly specified, or "
           "if another android tool such as Android Studio is interfering with the debug "
           "connection.\n\n"
           "Close <b>all</b> instances of Android Studio or other Android programs "
           "and try again.</html>")
            .arg(exe));
    return;
  }

  if(ret.result.code != ResultCode::Succeeded)
  {
    RDDialog::critical(
        this, tr("Error launching capture"),
        tr("Error launching %1 for capture.\n\n%2").arg(exe).arg(ret.result.Message()));
    return;
  }

  LiveCapture *live = new LiveCapture(
      m_Ctx,
      m_Ctx.Replay().CurrentRemote().IsValid() ? m_Ctx.Replay().CurrentRemote().Hostname() : "",
      m_Ctx.Replay().CurrentRemote().IsValid() ? m_Ctx.Replay().CurrentRemote().Name() : "",
      ret.ident, this, this);
  ShowLiveCapture(live);
  callback(live);

  // Keep the custom API Monitor attached to newly created capture connections.
  CaptureContext &ctx = static_cast<CaptureContext &>(m_Ctx);
  if(ctx.HasApiMonitorWindow())
    ctx.GetApiMonitorWindow()->SetTargetConnection(live);
}

void MainWindow::OnInjectTrigger(uint32_t PID, const rdcarray<EnvironmentModification> &env,
                                 const QString &name, CaptureOptions opts,
                                 std::function<void(ICaptureConnection *)> callback)
{
  if(!PromptCloseCapture())
    return;

  ExecuteResult ret = {};

  LambdaThread *th = new LambdaThread([this, PID, env, name, opts, callback, &ret]() {
    QString capturefile = m_Ctx.TempCaptureFilename(name);

    ret = RENDERDOC_InjectIntoProcess(PID, env, capturefile, opts, false);
  });
  th->start();
  // wait a few ms before popping up a progress bar
  th->wait(500);
  if(th->isRunning())
  {
    ShowProgressDialog(this, tr("Injecting into %1, please wait...").arg(PID),
                       [th]() { return !th->isRunning(); });
  }
  th->deleteLater();

  if(ret.result.code != ResultCode::Succeeded)
  {
    RDDialog::critical(
        this, tr("Error injecting into process"),
        tr("Error injecting into process %1 for capture.\n\n%2").arg(PID).arg(ret.result.Message()));
    return;
  }

  LiveCapture *live = new LiveCapture(m_Ctx, QString(), QString(), ret.ident, this, this);
  ShowLiveCapture(live);
  callback(live);

  // Keep the custom API Monitor attached to newly created capture connections.
  CaptureContext &ctx = static_cast<CaptureContext &>(m_Ctx);
  if(ctx.HasApiMonitorWindow())
    ctx.GetApiMonitorWindow()->SetTargetConnection(live);
}

void MainWindow::LoadCapture(const QString &filename, const ReplayOptions &opts, bool temporary,
                             bool local)
{
  if(PromptCloseCapture())
  {
    if(m_Ctx.IsCaptureLoading())
      return;

    QString driver;
    QString machineIdent;
    ReplaySupport support = ReplaySupport::Unsupported;

    bool remoteReplay = !local || m_Ctx.Replay().CurrentRemote().IsConnected();

    if(local)
    {
      ICaptureFile *file = RENDERDOC_OpenCaptureFile();

      ResultDetails result = file->OpenFile(filename, "rdc", NULL);

      if(!result.OK())
      {
        RDDialog::critical(this, tr("Error opening capture"),
                           tr("Couldn't open file '%1'\n%2").arg(filename).arg(result.Message()));

        file->Shutdown();
        return;
      }

      driver = file->DriverName();
      machineIdent = file->RecordedMachineIdent();
      support = file->LocalReplaySupport();

      file->Shutdown();

      // if the return value suggests remote replay, and it's not already selected, AND the user
      // hasn't previously chosen to always replay locally without being prompted, ask if they'd
      // prefer to switch to a remote context for replaying.
      if(support == ReplaySupport::SuggestRemote && !remoteReplay &&
         !m_Ctx.Config().AlwaysReplayLocally)
      {
        SuggestRemoteDialog dialog(driver, machineIdent, this);

        FillRemotesMenu(dialog.remotesMenu(), false);

        dialog.remotesAdded();

        RDDialog::show(&dialog);

        if(dialog.choice() == SuggestRemoteDialog::Cancel)
        {
          return;
        }
        else if(dialog.choice() == SuggestRemoteDialog::Remote)
        {
          // we only get back here from the dialog once the context switch has begun,
          // so contextChooser will have been disabled.
          // Check once to see if it's enabled before even popping up the dialog in case
          // it has finished already. Otherwise pop up a waiting dialog until it completes
          // one way or another, then process the result.

          if(!contextChooser->isEnabled())
          {
            ShowProgressDialog(this, tr("Please Wait - Checking remote connection..."),
                               [this]() { return contextChooser->isEnabled(); });
          }

          remoteReplay = m_Ctx.Replay().CurrentRemote().IsConnected();

          if(!remoteReplay)
          {
            QString remoteMessage = tr("Failed to make a connection to the remote server.\n\n");

            remoteMessage += tr("More information may be available in the status bar.");

            RDDialog::information(this, tr("Couldn't connect to remote server"), remoteMessage);
            return;
          }
        }
        else
        {
          // nothing to do - we just continue replaying locally
          // however we need to check if the user selected 'always replay locally' and
          // set that bit as sticky in the config
          if(dialog.alwaysReplayLocally())
          {
            m_Ctx.Config().AlwaysReplayLocally = true;

            m_Ctx.Config().Save();
          }
        }
      }

      if(remoteReplay)
      {
        support = ReplaySupport::Unsupported;

        rdcarray<rdcstr> remoteDrivers = m_Ctx.Replay().GetRemoteSupport();

        for(const rdcstr &d : remoteDrivers)
        {
          if(driver == QString(d))
            support = ReplaySupport::Supported;
        }
      }
    }

    QString origFilename = filename;

    // if driver is empty something went wrong loading the capture, let it be handled as usual
    // below. Otherwise indicate that support is missing.
    if(!driver.isEmpty() && support == ReplaySupport::Unsupported)
    {
      if(remoteReplay)
      {
        QString remoteMessage =
            tr("This capture was captured with %1 and cannot be replayed on %2.\n\n")
                .arg(driver)
                .arg(m_Ctx.Replay().CurrentRemote().Name());

        remoteMessage += tr("Try selecting a different remote context in the status bar.");

        RDDialog::critical(this, tr("Unsupported capture driver"), remoteMessage);
      }
      else
      {
        QString remoteMessage =
            tr("This capture was captured with %1 and cannot be replayed locally.\n\n").arg(driver);

        remoteMessage += tr("Try selecting a remote context in the status bar.");

        RDDialog::critical(this, tr("Unsupported capture driver"), remoteMessage);
      }

      return;
    }
    else
    {
      QString fileToLoad = filename;

      if(remoteReplay && local)
      {
        fileToLoad = m_Ctx.Replay().CopyCaptureToRemote(filename, this);

        // deliberately leave local as true so that we keep referring to the locally saved capture

        // some error
        if(fileToLoad.isEmpty())
        {
          RDDialog::critical(this, tr("Error copying to remote"),
                             tr("Couldn't copy %1 to remote host for replaying").arg(filename));
          return;
        }
      }

      statusText->setText(tr("Loading %1...").arg(origFilename));

      if(driver == lit("Image"))
      {
        ANALYTIC_SET(UIFeatures.ImageViewer, true);
      }

      m_Ctx.LoadCapture(fileToLoad, opts, origFilename, temporary, local);
    }

    if(local && !temporary)
    {
      m_Ctx.Config().LastCaptureFilePath = QFileInfo(filename).absolutePath();
    }
  }
}

void MainWindow::OpenCaptureConfigFile(const QString &filename, bool exe)
{
  ICaptureDialog *capDialog = m_Ctx.GetCaptureDialog();

  if(exe)
    capDialog->SetExecutableFilename(filename);
  else
    capDialog->LoadSettings(filename);

  if(!ui->toolWindowManager->toolWindows().contains(capDialog->Widget()))
    ui->toolWindowManager->addToolWindow(capDialog->Widget(), mainToolArea());

  ToolWindowManager::raiseToolWindow(capDialog->Widget());
}

QString MainWindow::GetSavePath(QString title, QString filter)
{
  QString dir;

  if(!m_Ctx.Config().DefaultCaptureSaveDirectory.isEmpty())
  {
    if(m_LastSaveCapturePath.isEmpty())
      dir = m_Ctx.Config().DefaultCaptureSaveDirectory;
    else
      dir = m_LastSaveCapturePath;
  }

  if(title.isEmpty())
    title = tr("Save Capture As");

  if(filter.isEmpty())
    filter = tr("Capture Files (*.rdc)");

  QString filename = RDDialog::getSaveFileName(this, title, dir, filter);

  if(!filename.isEmpty())
  {
    QDir dirinfo = QFileInfo(filename).dir();
    if(dirinfo.exists())
      m_LastSaveCapturePath = dirinfo.absolutePath();

    return filename;
  }

  return QString();
}

bool MainWindow::PromptSaveCaptureAs()
{
  QString saveFilename = GetSavePath();

  if(!saveFilename.isEmpty())
    return SaveCurrentCapture(saveFilename);

  return false;
}

bool MainWindow::SaveCurrentCapture(QString saveFilename)
{
  QString origFilename = m_Ctx.GetCaptureFilename();

  bool success = m_Ctx.SaveCaptureTo(saveFilename);

  if(!success)
    return false;

  AddRecentFile(m_Ctx.Config().RecentCaptureFiles, saveFilename);
  PopulateRecentCaptureFiles();
  SetTitle(saveFilename);

  for(LiveCapture *live : m_LiveCaptures)
    live->fileSaved(origFilename, saveFilename);

  ui->action_Save_Capture_Inplace->setEnabled(false);

  return true;
}

void MainWindow::exportCapture(const CaptureFileFormat &fmt)
{
  if(!m_Ctx.IsCaptureLocal())
  {
    RDDialog::information(
        this, tr("Save changes to capture?"),
        tr("The capture is on a remote host, it must be saved locally before it can be exported."));
    PromptSaveCaptureAs();
    return;
  }

  QString saveFilename =
      GetSavePath(tr("Export Capture As"),
                  tr("%1 Files (*.%2)").arg(QString(fmt.name)).arg(QString(fmt.extension)));

  if(!saveFilename.isEmpty())
    m_Ctx.ExportCapture(fmt, saveFilename);
}

bool MainWindow::PromptCloseCapture()
{
  if(!m_Ctx.IsCaptureLoaded())
    return true;

  QString deletepath;
  bool caplocal = false;

  if(m_OwnTempCapture && m_Ctx.IsCaptureTemporary())
  {
    QString temppath = m_Ctx.GetCaptureFilename();
    caplocal = m_Ctx.IsCaptureLocal();

    QMessageBox::StandardButton res =
        RDDialog::question(this, tr("Unsaved capture"), tr("Save this capture?"),
                           QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);

    if(res == QMessageBox::Cancel)
      return false;

    if(res == QMessageBox::Yes)
    {
      bool success = PromptSaveCaptureAs();

      if(!success)
      {
        return false;
      }
    }

    if(temppath != m_Ctx.GetCaptureFilename() || res == QMessageBox::No)
      deletepath = temppath;
    m_OwnTempCapture = false;
  }
  else if(m_Ctx.GetCaptureModifications() != CaptureModifications::NoModifications)
  {
    QString text = tr("This capture has the following modifications:\n\n");

    CaptureModifications mods = m_Ctx.GetCaptureModifications();

    if(mods & CaptureModifications::Renames)
      text += tr("Resources have been renamed.\n");
    if(mods & CaptureModifications::Bookmarks)
      text += tr("Bookmarks have been changed.\n");
    if(mods & CaptureModifications::Notes)
      text += tr("Capture notes have been changed.\n");
    if(mods & CaptureModifications::EditedShaders)
      text += tr("Edited shaders have been changed.\n");

    bool saveas = false;

    if(m_Ctx.IsCaptureLocal())
    {
      text += tr("\nWould you like to save those changes to '%1'?").arg(m_Ctx.GetCaptureFilename());
    }
    else
    {
      saveas = true;
      text +=
          tr("\nThe capture is on a remote host, would you like to save these changes locally?");
    }

    QMessageBox::StandardButton res =
        RDDialog::question(this, tr("Save changes to capture?"), text,
                           QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);

    if(res == QMessageBox::Cancel)
      return false;

    if(res == QMessageBox::Yes)
    {
      bool success = false;

      if(saveas)
        success = PromptSaveCaptureAs();
      else
        success = m_Ctx.SaveCaptureTo(m_Ctx.GetCaptureFilename());

      if(!success)
        return false;
    }
  }

  m_Ctx.CloseCapture();

  if(!deletepath.isEmpty())
  {
    m_Ctx.Replay().DeleteCapture(deletepath, caplocal);
    RemoveRecentCapture(deletepath);
  }

  return true;
}

void MainWindow::SetTitle(const QString &filename)
{
  QString prefix;

  if(m_Ctx.IsCaptureLoaded() && !filename.isEmpty())
  {
    prefix = QFileInfo(filename).fileName();
    if(m_Ctx.APIProps().degraded)
      prefix += tr(" !DEGRADED PERFORMANCE!");
    prefix += lit(" - ");
  }

  if(m_Ctx.Replay().CurrentRemote().IsValid())
    prefix += tr("Remote: %1 - ").arg(m_Ctx.Replay().CurrentRemote().Name());

  QString text = prefix + lit("RdcBread ");    // i18n-ignore: window display brand

  // Build configuration/commit details remain available through diagnostics.
  text += lit(BREAD_FULL_VERSION_STRING);

  if(IsRunningAsAdmin())
    text += tr(" (Administrator)");

  if(QString::fromLatin1(RENDERDOC_GetVersionString()) != lit(MAJOR_MINOR_VERSION_STRING))
    text += tr(" - !! VERSION MISMATCH DETECTED !!");

  setWindowTitle(text);
}

void MainWindow::SetTitle()
{
  SetTitle(m_Ctx.GetCaptureFilename());
}

bool MainWindow::HandleMismatchedVersions()
{
  if(IsVersionMismatched())
  {
    qCritical() << "Version mismatch between UI (" << lit(MAJOR_MINOR_VERSION_STRING) << ")"
                << "and core"
                << "(" << QString::fromUtf8(RENDERDOC_GetVersionString()) << ")";

#if !RENDERDOC_OFFICIAL_BUILD
    RDDialog::critical(
        this, tr("Unofficial build - mismatched versions"),
        tr("You are running an unofficial build with mismatched core and UI versions.\n"
           "Double check where you got your build from and do a sanity check!"));
#else
    QMessageBox::StandardButton res = RDDialog::critical(
        this, tr("Mismatched versions"),
        tr("RenderDoc has detected mismatched versions between its internal module and UI.\n"
           "This is likely caused by a buggy update in the past which partially updated your "
           "install."
           "Likely because a program was running with renderdoc while the update happened.\n"
           "You should reinstall RenderDoc immediately as this configuration is almost guaranteed "
           "to crash.\n\n"
           "Would you like to open the downloads page to reinstall?"),
        QMessageBox::Yes | QMessageBox::No);

    if(res == QMessageBox::Yes)
      QDesktopServices::openUrl(BreadRelease::ReleasesPage());

    SetUpdateAvailable();
#endif
    return true;
  }

  return false;
}

bool MainWindow::IsVersionMismatched()
{
  return QString::fromLatin1(RENDERDOC_GetVersionString()) != lit(MAJOR_MINOR_VERSION_STRING);
}

void MainWindow::ClearRecentCaptureFiles()
{
  m_Ctx.Config().RecentCaptureFiles.clear();
  PopulateRecentCaptureFiles();
}

void MainWindow::PopulateRecentCaptureFiles()
{
  ui->menu_Recent_Capture_Files->clear();

  ui->menu_Recent_Capture_Files->setEnabled(false);

  int idx = 1;
  for(int i = m_Ctx.Config().RecentCaptureFiles.count() - 1; i >= 0; i--)
  {
    QString filename = m_Ctx.Config().RecentCaptureFiles[i];
    QString filenameDisplay = filename;
    filenameDisplay.replace(QLatin1Char('&'), lit("&&"));
    ui->menu_Recent_Capture_Files->addAction(QFormatStr("&%1 %2").arg(idx).arg(filenameDisplay),
                                             [this, filename] { recentCaptureFile(filename); });
    idx++;

    ui->menu_Recent_Capture_Files->setEnabled(true);

    // only populate the 9 most recent, even if more exist in memory
    if(idx == 10)
      break;
  }

  ui->menu_Recent_Capture_Files->addSeparator();
  ui->menu_Recent_Capture_Files->addAction(ui->action_Clear_Capture_Files_History);
}

void MainWindow::ClearRecentCaptureSettings()
{
  m_Ctx.Config().RecentCaptureSettings.clear();
  PopulateRecentCaptureSettings();
}

void MainWindow::PythonStatusUpdate()
{
  int num = m_Ctx.Extensions().GetLoadedExtensions().count();

  if(num > 0 || PythonContext::IsDebuggerConnected())
  {
    // extensions can't be unloaded so we can just unconditionally show this now
    extensionStatus->setVisible(true);

    QString text = tr("%n extension(s) active", NULL, num);

    bool reloadVisible = false;
    for(const ExtensionMetadata &m : m_Ctx.Extensions().GetInstalledExtensions())
    {
      if(m.hasChanges)
      {
        text += tr(" (changed on disk)");
        reloadVisible = true;
        break;
      }
    }
    for(const ExtensionMetadata &m : m_Ctx.Extensions().GetInstalledExtensions())
    {
      if(m.failedLoad)
      {
        text += tr(" (some failed to load)");
        reloadVisible = true;
        break;
      }
    }
    extensionReload->setVisible(reloadVisible);

    if(PythonContext::IsDebuggerConnected())
      text += tr(": Python debugger connected");
    extensionStatus->setText(text);
  }
}

void MainWindow::networkRequestFailed(QUrl url, QString error)
{
  if(m_NetworkFailCallbacks.contains(url))
  {
    m_NetworkFailCallbacks[url](error);
    m_NetworkFailCallbacks.remove(url);
  }
}

void MainWindow::networkRequestCompleted(QUrl url, QByteArray replyData)
{
  if(m_NetworkCompleteCallbacks.contains(url))
  {
    m_NetworkCompleteCallbacks[url](replyData);
    m_NetworkCompleteCallbacks.remove(url);
  }
}

void MainWindow::PopulateRecentCaptureSettings()
{
  ui->menu_Recent_Capture_Settings->clear();

  ui->menu_Recent_Capture_Settings->setEnabled(false);

  int idx = 1;
  for(int i = m_Ctx.Config().RecentCaptureSettings.count() - 1; i >= 0; i--)
  {
    QString filename = m_Ctx.Config().RecentCaptureSettings[i];
    QString filenameDisplay = filename;
    filenameDisplay.replace(QLatin1Char('&'), lit("&&"));
    ui->menu_Recent_Capture_Settings->addAction(QFormatStr("&%1 %2").arg(idx).arg(filenameDisplay),
                                                [this, filename] { recentCaptureSetting(filename); });
    idx++;

    ui->menu_Recent_Capture_Settings->setEnabled(true);

    // only populate the 9 most recent, even if more exist in memory
    if(idx == 10)
      break;
  }

  ui->menu_Recent_Capture_Settings->addSeparator();
  ui->menu_Recent_Capture_Settings->addAction(ui->action_Clear_Capture_Settings_History);
}

void MainWindow::on_action_Clear_Reported_Bugs_triggered()
{
  ui->menu_Reported_Bugs->clear();
  ui->menu_Reported_Bugs->setEnabled(false);

  m_Ctx.Config().CrashReport_ReportedBugs.clear();
  m_Ctx.Config().Save();
}

void MainWindow::PopulateReportedBugs()
{
  ui->menu_Reported_Bugs->clear();

  ui->menu_Reported_Bugs->setEnabled(false);

  bool unread = false;

  int idx = 1;
  for(int i = m_Ctx.Config().CrashReport_ReportedBugs.count() - 1; i >= 0; i--)
  {
    BugReport &bug = m_Ctx.Config().CrashReport_ReportedBugs[i];
    QString fmt = tr("&%1: Bug reported at %2");

    if(bug.unreadUpdates)
      fmt = tr("&%1: (Update) Bug reported at %2");

    QAction *action = ui->menu_Reported_Bugs->addAction(
        fmt.arg(idx).arg(QDateTime(bug.submitDate).toString()), [this, i] {
          BugReport &bug = m_Ctx.Config().CrashReport_ReportedBugs[i];

          QDesktopServices::openUrl(QString(bug.URL()));

          bug.unreadUpdates = false;
          m_Ctx.Config().Save();

          PopulateReportedBugs();
        });
    idx++;

    if(bug.unreadUpdates)
    {
      action->setIcon(Icons::bug());
      unread = true;
    }

    ui->menu_Reported_Bugs->setEnabled(true);
  }

  ui->menu_Reported_Bugs->addSeparator();
  ui->menu_Reported_Bugs->addAction(ui->action_Clear_Reported_Bugs);

  if(unread)
  {
    ui->menu_Help->setIcon(Icons::bug());
    ui->menu_Reported_Bugs->setIcon(Icons::bug());
  }
  else
  {
    ui->menu_Help->setIcon(QIcon());
    ui->menu_Reported_Bugs->setIcon(QIcon());
  }
}

void MainWindow::CheckUpdates(bool forceCheck)
{
  if(!updateAction || m_CheckingForUpdates ||
     (!forceCheck && !m_Ctx.Config().CheckUpdate_AllowChecks))
    return;

  const QString version = BreadRelease::InstalledVersion();
  if(version.isEmpty())
  {
    if(forceCheck &&
       RDDialog::question(this, tr("RdcBread updates"),
                          tr("Automatic installation is available for standard portable releases. "
                             "Open the GitHub releases page?"),
                          QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes)
      QDesktopServices::openUrl(BreadRelease::ReleasesPage());
    return;
  }

  if(IsVersionMismatched())
  {
    if(forceCheck)
      HandleMismatchedVersions();
    return;
  }

  PersistentConfig &config = m_Ctx.Config();
  // Invalidate the old upstream response and checks for a different Bread version.
  const QString cacheVersion =
      lit("bread/github/v2/") + version;    // i18n-ignore: update cache identity prefix.
  const bool sameVersion = QString(config.CheckUpdate_CurrentVersion) == cacheVersion;
  if(!sameVersion)
  {
    config.CheckUpdate_UpdateAvailable = false;
    config.CheckUpdate_UpdateResponse = "";
    config.CheckUpdate_CurrentVersion = cacheVersion;
    config.CheckUpdate_LastUpdate = QDateTime::fromMSecsSinceEpoch(0, Qt::UTC);
  }

  updateAction->setVisible(config.CheckUpdate_UpdateAvailable);

  const QDateTime now = QDateTime::currentDateTimeUtc();
  const qint64 elapsed = QDateTime(config.CheckUpdate_LastUpdate).secsTo(now);
  if(!forceCheck && sameVersion && elapsed >= 0 && elapsed < 24 * 60 * 60)
    return;

  m_CheckingForUpdates = true;
  ui->action_Check_for_Updates->setEnabled(false);
  const QString updateStatus = forceCheck ? tr("Checking for updates...") : QString();
  if(!updateStatus.isEmpty())
    statusText->setText(updateStatus);

  BreadRelease::Check(
      this, version,
      [this, updateStatus, forceCheck, version](const QByteArray &response, const QString &error) {
        m_CheckingForUpdates = false;
        ui->action_Check_for_Updates->setEnabled(true);
        if(!updateStatus.isEmpty() && statusText->text() == updateStatus)
          statusText->clear();

        if(response.isEmpty())
        {
          ReportUpdateCheckFailure(error, forceCheck);
          return;
        }
        const BreadRelease release = BreadRelease::FromGitHub(response);
        if(release.version.isEmpty())
        {
          ReportUpdateCheckFailure(tr("GitHub returned invalid release information."), forceCheck);
          return;
        }
        PersistentConfig &cfg = m_Ctx.Config();
        if(!forceCheck && !cfg.CheckUpdate_AllowChecks)
          return;

        const bool newer =
            QVersionNumber::fromString(release.version) > QVersionNumber::fromString(version);
        cfg.CheckUpdate_LastUpdate = QDateTime::currentDateTimeUtc();
        cfg.CheckUpdate_UpdateAvailable = newer && cfg.CheckUpdate_AllowChecks;
        cfg.CheckUpdate_UpdateResponse = cfg.CheckUpdate_UpdateAvailable ? response.constData() : "";
        cfg.Save();
        updateAction->setVisible(cfg.CheckUpdate_UpdateAvailable);

        if(newer)
          UpdatePopup(version, response, !forceCheck);
        else if(forceCheck)
          RDDialog::information(this, tr("Latest version"),
                                tr("You are running the latest version."));
      });
}

void MainWindow::ReportUpdateCheckFailure(const QString &error, bool manual)
{
  qWarning() << "Bread release check failed:" << error;
  if(manual && RDDialog::question(
                   this, tr("Could not check for updates"),
                   tr("RdcBread could not check GitHub for updates. Open the releases page?"),
                   QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes)
    QDesktopServices::openUrl(BreadRelease::ReleasesPage());
}

void MainWindow::SetUpdateAvailable()
{
  if(updateAction)
    updateAction->setVisible(true);
}

void MainWindow::UpdatePopup(const QString &version, const QByteArray &response, bool automatic)
{
  if(m_UpdateDialog)
  {
    if(!automatic)
    {
      m_UpdateDialog->raise();
      m_UpdateDialog->activateWindow();
    }
    return;
  }

  const BreadRelease release = BreadRelease::FromGitHub(response);
  if(version.isEmpty() || release.version.isEmpty() ||
     QVersionNumber::fromString(release.version) <= QVersionNumber::fromString(version))
    return;

  UpdateDialog *dialog = new UpdateDialog(version, release, this);
  m_UpdateDialog = dialog;
  dialog->setAttribute(Qt::WA_ShowWithoutActivating, automatic);
  QObject::connect(dialog, &QDialog::finished, this, [this, dialog, version, release](int result) {
    m_UpdateDialog = nullptr;
    dialog->deleteLater();
    if(result != QDialog::Accepted)
      return;

    std::unique_ptr<QTemporaryDir> staging = dialog->TakeStaging();
    if(!staging || !close())
      return;

    if(UpdateDialog::StartInstaller(*staging, version, release))
      staging->setAutoRemove(false);
    else
    {
      show();
      RDDialog::critical(this, tr("Could not start the update"),
                         tr("RdcBread could not start the update installer."));
    }
  });
  dialog->show();
}

void MainWindow::ShowLiveCapture(LiveCapture *live)
{
  m_LiveCaptures.push_back(live);

  if(m_Ctx.HasCaptureDialog())
    m_Ctx.AddDockWindow(live, DockReference::AddTo, m_Ctx.GetCaptureDialog()->Widget());
  else
    m_Ctx.AddDockWindow(live, DockReference::MainToolArea, this);
}

void MainWindow::LiveCaptureClosed(LiveCapture *live)
{
  m_LiveCaptures.removeOne(live);
}

namespace
{
CaptureOptions parseBreadCaptureOptions(const QJsonObject &obj)
{
  CaptureOptions opts;
  if(obj.contains(QStringLiteral("allow_fullscreen")))
    opts.allowFullscreen = obj.value(QStringLiteral("allow_fullscreen")).toBool(opts.allowFullscreen);
  if(obj.contains(QStringLiteral("allow_vsync")))
    opts.allowVSync = obj.value(QStringLiteral("allow_vsync")).toBool(opts.allowVSync);
  if(obj.contains(QStringLiteral("hook_into_children")))
    opts.hookIntoChildren =
        obj.value(QStringLiteral("hook_into_children")).toBool(opts.hookIntoChildren);
  if(obj.contains(QStringLiteral("capture_callstacks")))
    opts.captureCallstacks =
        obj.value(QStringLiteral("capture_callstacks")).toBool(opts.captureCallstacks);
  if(obj.contains(QStringLiteral("capture_callstacks_only_actions")))
    opts.captureCallstacksOnlyActions =
        obj.value(QStringLiteral("capture_callstacks_only_actions"))
            .toBool(opts.captureCallstacksOnlyActions);
  if(obj.contains(QStringLiteral("api_validation")))
    opts.apiValidation = obj.value(QStringLiteral("api_validation")).toBool(opts.apiValidation);
  if(obj.contains(QStringLiteral("ref_all_resources")))
    opts.refAllResources =
        obj.value(QStringLiteral("ref_all_resources")).toBool(opts.refAllResources);
  if(obj.contains(QStringLiteral("capture_all_cmd_lists")))
    opts.captureAllCmdLists =
        obj.value(QStringLiteral("capture_all_cmd_lists")).toBool(opts.captureAllCmdLists);
  if(obj.contains(QStringLiteral("verify_buffer_access")))
    opts.verifyBufferAccess =
        obj.value(QStringLiteral("verify_buffer_access")).toBool(opts.verifyBufferAccess);
  if(obj.contains(QStringLiteral("delay_for_debugger")))
    opts.delayForDebugger =
        uint32_t(qMax(0, obj.value(QStringLiteral("delay_for_debugger")).toInt(0)));
  if(obj.contains(QStringLiteral("soft_memory_limit")))
    opts.softMemoryLimit =
        uint32_t(qMax(0, obj.value(QStringLiteral("soft_memory_limit")).toInt(0)));
  return opts;
}

rdcarray<EnvironmentModification> parseBreadEnvMods(const QJsonArray &arr)
{
  rdcarray<EnvironmentModification> mods;
  for(const QJsonValue &v : arr)
  {
    const QJsonObject item = v.toObject();
    const QString name = item.value(QStringLiteral("name")).toString().trimmed();
    if(name.isEmpty())
      continue;
    EnvironmentModification mod;
    mod.name = name;
    mod.value = item.value(QStringLiteral("value")).toString();
    const QString op = item.value(QStringLiteral("mod")).toString().toLower();
    if(op == QStringLiteral("append"))
      mod.mod = EnvMod::Append;
    else if(op == QStringLiteral("prepend"))
      mod.mod = EnvMod::Prepend;
    else
      mod.mod = EnvMod::Set;
    const QString sep = item.value(QStringLiteral("sep")).toString().toLower();
    if(sep == QStringLiteral("semicolon"))
      mod.sep = EnvSep::SemiColon;
    else if(sep == QStringLiteral("colon"))
      mod.sep = EnvSep::Colon;
    else if(sep == QStringLiteral("nosep") || sep == QStringLiteral("none"))
      mod.sep = EnvSep::NoSep;
    else
      mod.sep = EnvSep::Platform;
    mods.push_back(mod);
  }
  return mods;
}

void setCoreStringSetting(const char *key, const QString &value)
{
  SDObject *setting = RENDERDOC_SetConfigSetting(key);
  if(setting)
    setting->data.str = value.toUtf8().data();
}

QString readRecentLogTail(int maxLines)
{
  const QString logPath = QString::fromUtf8(RENDERDOC_GetLogFile());
  if(logPath.isEmpty())
    return QString();
  QFile f(logPath);
  if(!f.open(QIODevice::ReadOnly | QIODevice::Text))
    return QString();
  const qint64 maxBytes = 65536;
  if(f.size() > maxBytes)
    f.seek(f.size() - maxBytes);
  const QString text = QString::fromUtf8(f.readAll());
  QStringList lines = text.split(QLatin1Char('\n'));
  const int keep = qBound(10, maxLines, 300);
  if(lines.size() > keep)
    lines = lines.mid(lines.size() - keep);
  return lines.join(QLatin1Char('\n'));
}

QJsonObject breadHelperBinariesStatus()
{
  const QDir appDir(QCoreApplication::applicationDirPath());
  QDir x86Dir(appDir.filePath(QStringLiteral("x86")));
  if(!x86Dir.exists())
  {
    QDir devWin32(appDir.filePath(QStringLiteral("../../Win32/Development")));
    if(devWin32.exists())
      x86Dir = devWin32;
  }
  return QJsonObject{
      {QStringLiteral("app_dir"), appDir.absolutePath()},
      {QStringLiteral("BreadCore_x64"),
       QFileInfo::exists(appDir.filePath(QStringLiteral("BreadCore.dll")))},
      {QStringLiteral("BreadCapture_x64"),
       QFileInfo::exists(appDir.filePath(QStringLiteral("BreadCapture.dll")))},
      {QStringLiteral("BreadLaunch_x64"),
       QFileInfo::exists(appDir.filePath(QStringLiteral("BreadLaunch.exe")))},
      {QStringLiteral("BreadShim_x64"),
       QFileInfo::exists(appDir.filePath(QStringLiteral("BreadShim64.dll")))},
      {QStringLiteral("BreadLaunch_x86"),
       QFileInfo::exists(x86Dir.filePath(QStringLiteral("BreadLaunch.exe")))},
      {QStringLiteral("BreadShim_x86"),
       QFileInfo::exists(x86Dir.filePath(QStringLiteral("BreadShim32.dll")))},
  };
}

QJsonObject breadVulkanLayerStatus()
{
  VulkanLayerRegistrationInfo info;
  const bool needReg = RENDERDOC_NeedVulkanLayerRegistration(&info);
  QJsonArray otherJsons;
  for(const rdcstr &j : info.otherJSONs)
    otherJsons.append(QString(j));
  return QJsonObject{
      {QStringLiteral("needs_registration"), needReg},
      {QStringLiteral("this_registered"),
       bool(info.flags & VulkanLayerFlags::ThisInstallRegistered)},
      {QStringLiteral("other_conflicts"),
       bool(info.flags & VulkanLayerFlags::OtherInstallsRegistered)},
      {QStringLiteral("need_elevation"), bool(info.flags & VulkanLayerFlags::NeedElevation)},
      {QStringLiteral("unfixable"), bool(info.flags & VulkanLayerFlags::Unfixable)},
      {QStringLiteral("other_manifests"), otherJsons},
  };
}

QJsonObject inspectTargetExecutableInfo(const QString &rawExePath)
{
  QString exePath = rawExePath.trimmed();
  if(exePath.startsWith(QLatin1Char('"')) && exePath.endsWith(QLatin1Char('"')) &&
     exePath.length() > 2)
    exePath = exePath.mid(1, exePath.length() - 2);

  QFileInfo fi(exePath);
  QJsonObject out{{QStringLiteral("exe_path"), QDir::toNativeSeparators(fi.absoluteFilePath())},
                  {QStringLiteral("exists"), fi.exists() && fi.isFile()},
                  {QStringLiteral("file_name"), fi.fileName()},
                  {QStringLiteral("working_dir"), QDir::toNativeSeparators(fi.absolutePath())},
                  {QStringLiteral("is_bread_admin"), IsRunningAsAdmin()}};
  if(!fi.exists() || !fi.isFile())
    return out;

  out.insert(QStringLiteral("file_size"), double(fi.size()));

  QString peArch = QStringLiteral("unknown");
  bool requiresAdmin = false;
  QFile exeFile(fi.absoluteFilePath());
  if(exeFile.open(QIODevice::ReadOnly))
  {
    const QByteArray header = exeFile.read(4096);
    if(header.size() >= 0x40 && header[0] == 'M' && header[1] == 'Z')
    {
      uint32_t peOffset = 0;
      memcpy(&peOffset, header.constData() + 0x3C, sizeof(uint32_t));
      if(peOffset + 6 <= uint32_t(header.size()) && header[int(peOffset)] == 'P' &&
         header[int(peOffset + 1)] == 'E')
      {
        uint16_t machine = 0;
        memcpy(&machine, header.constData() + peOffset + 4, sizeof(uint16_t));
        if(machine == 0x8664)
          peArch = QStringLiteral("x64");
        else if(machine == 0x014c)
          peArch = QStringLiteral("x86");
        else if(machine == 0xAA64)
          peArch = QStringLiteral("arm64");
      }
    }
    // Scan tail/manifest region for UAC requireAdministrator marker.
    const qint64 scanSize = qMin<qint64>(fi.size(), 2 * 1024 * 1024);
    if(fi.size() > scanSize)
      exeFile.seek(fi.size() - scanSize);
    else
      exeFile.seek(0);
    const QByteArray tail = exeFile.read(scanSize);
    if(tail.contains("requireAdministrator"))
      requiresAdmin = true;
  }
  out.insert(QStringLiteral("pe_arch"), peArch);
  out.insert(QStringLiteral("requires_admin"), requiresAdmin);

  const QDir exeDir = fi.dir();
  QDir parentDir = exeDir;
  parentDir.cdUp();
  QDir grandParentDir = parentDir;
  grandParentDir.cdUp();

  QJsonArray detectedLaunchers;
  QJsonArray realGameCandidates;
  QJsonArray engineHints;
  QSet<QString> seenLaunchers;
  QSet<QString> seenCandidates;

  auto addLauncher = [&](const QString &type, const QString &path, const QString &launchUri,
                         const QString &note) {
    const QString key = type + QStringLiteral("|") + path.toLower() + QStringLiteral("|") +
                        launchUri.toLower();
    if(seenLaunchers.contains(key))
      return;
    seenLaunchers.insert(key);
    detectedLaunchers.append(QJsonObject{{QStringLiteral("type"), type},
                                         {QStringLiteral("path"), path},
                                         {QStringLiteral("uri"), launchUri},
                                         {QStringLiteral("note"), note}});
  };

  // Detect Steam metadata in exeDir, parentDir, or grandParentDir.
  for(const QDir &dir : {exeDir, parentDir, grandParentDir})
  {
    const QString appIdPath = dir.filePath(QStringLiteral("steam_appid.txt"));
    if(QFileInfo::exists(appIdPath))
    {
      QFile f(appIdPath);
      if(f.open(QIODevice::ReadOnly | QIODevice::Text))
      {
        const QString appId = QString::fromUtf8(f.readAll()).trimmed();
        if(!appId.isEmpty())
          addLauncher(QStringLiteral("steam"), appIdPath,
                      QStringLiteral("steam://rungameid/") + appId,
                      QStringLiteral("Found steam_appid.txt"));
      }
    }
    if(QFileInfo::exists(dir.filePath(QStringLiteral("steam_api64.dll"))) ||
       QFileInfo::exists(dir.filePath(QStringLiteral("steam_api.dll"))))
    {
      engineHints.append(QStringLiteral("steam_sdk"));
    }
    if(QFileInfo(dir.filePath(QStringLiteral(".egstore"))).isDir())
      addLauncher(QStringLiteral("epic"), dir.filePath(QStringLiteral(".egstore")), QString(),
                  QStringLiteral("Found Epic Games .egstore metadata"));
  }
  const QString lowerFull = fi.absoluteFilePath().toLower();
  if(lowerFull.contains(QStringLiteral("steamapps/common")) ||
     lowerFull.contains(QStringLiteral("steamapps\\common")))
  {
    engineHints.append(QStringLiteral("steamapps_library"));
    if(detectedLaunchers.isEmpty())
      addLauncher(QStringLiteral("steam"), QString(), QString(),
                  QStringLiteral("Executable is located inside a Steam steamapps/common folder"));
  }
  if(lowerFull.contains(QStringLiteral("wegame")))
    addLauncher(QStringLiteral("wegame"), QString(), QString(),
                QStringLiteral("Executable is located inside a WeGame directory"));

  // Engine & API hints.
  if(QFileInfo::exists(exeDir.filePath(QStringLiteral("UnityPlayer.dll"))))
    engineHints.append(QStringLiteral("unity"));
  if(QFileInfo::exists(exeDir.filePath(QStringLiteral("d3d12.dll"))) ||
     QFileInfo(exeDir.filePath(QStringLiteral("D3D12"))).isDir())
    engineHints.append(QStringLiteral("d3d12_local"));
  if(QFileInfo::exists(exeDir.filePath(QStringLiteral("vulkan-1.dll"))))
    engineHints.append(QStringLiteral("vulkan_local"));

  // Check for Unreal Engine shipping binaries if user gave a root stub executable.
  QDirIterator ueIt(exeDir.absolutePath(), QStringList() << QStringLiteral("*-Win64-Shipping.exe")
                                                         << QStringLiteral("*-Win32-Shipping.exe"),
                    QDir::Files, QDirIterator::Subdirectories);
  int ueScanned = 0;
  while(ueIt.hasNext() && ueScanned < 20)
  {
    const QString candidate = QDir::toNativeSeparators(ueIt.next());
    ueScanned++;
    if(candidate.compare(QDir::toNativeSeparators(fi.absoluteFilePath()), Qt::CaseInsensitive) !=
           0 &&
       !seenCandidates.contains(candidate.toLower()))
    {
      seenCandidates.insert(candidate.toLower());
      realGameCandidates.append(candidate);
      engineHints.append(QStringLiteral("unreal_shipping_binary"));
    }
  }

  // Scan exeDir and parentDir for sibling launcher/updater executables.
  const QStringList launcherTokens = {QStringLiteral("launcher"), QStringLiteral("start"),
                                      QStringLiteral("bootstrap"), QStringLiteral("updater"),
                                      QStringLiteral("hoyoplay"), QStringLiteral("wegame"),
                                      QStringLiteral("rail"), QStringLiteral("client")};
  for(const QDir &dir : {exeDir, parentDir})
  {
    const QFileInfoList exes = dir.entryInfoList(QStringList() << QStringLiteral("*.exe"),
                                                 QDir::Files | QDir::Readable);
    for(const QFileInfo &candidateFi : exes)
    {
      const QString candLower = candidateFi.fileName().toLower();
      if(candidateFi.absoluteFilePath().compare(fi.absoluteFilePath(), Qt::CaseInsensitive) == 0)
        continue;
      if(candLower.contains(QStringLiteral("unins")) ||
         candLower.contains(QStringLiteral("crash")) ||
         candLower.contains(QStringLiteral("redist")) ||
         candLower.contains(QStringLiteral("vcredist")))
        continue;
      for(const QString &tok : launcherTokens)
      {
        if(candLower.contains(tok))
        {
          addLauncher(QStringLiteral("local_launcher"),
                      QDir::toNativeSeparators(candidateFi.absoluteFilePath()), QString(),
                      QStringLiteral("Detected sibling/parent launcher executable"));
          break;
        }
      }
    }
  }

  // Check if the supplied exe itself looks like a launcher stub.
  const QString selfLower = fi.fileName().toLower();
  bool looksLikeLauncher = false;
  for(const QString &tok : {QStringLiteral("launcher"), QStringLiteral("bootstrap"),
                            QStringLiteral("updater"), QStringLiteral("start")})
  {
    if(selfLower.contains(tok))
      looksLikeLauncher = true;
  }
  if(!realGameCandidates.isEmpty())
    looksLikeLauncher = true;

  QJsonArray recommended;
  if(looksLikeLauncher || !detectedLaunchers.isEmpty())
  {
    recommended.append(QStringLiteral("launch_with_hook_into_children"));
    recommended.append(QStringLiteral("process_watcher_with_launcher"));
    recommended.append(QStringLiteral("global_hook_window_hook"));
    recommended.append(QStringLiteral("global_hook_appinit"));
  }
  else
  {
    recommended.append(QStringLiteral("launch_and_inject_create_remote_thread"));
    recommended.append(QStringLiteral("launch_and_inject_queue_user_apc"));
    recommended.append(QStringLiteral("launch_and_inject_nt_create_thread_ex"));
    recommended.append(QStringLiteral("process_watcher_or_global_hook"));
  }

  out.insert(QStringLiteral("looks_like_launcher"), looksLikeLauncher);
  out.insert(QStringLiteral("detected_launchers"), detectedLaunchers);
  out.insert(QStringLiteral("real_game_exe_candidates"), realGameCandidates);
  out.insert(QStringLiteral("engine_hints"), engineHints);
  out.insert(QStringLiteral("recommended_strategies"), recommended);
  out.insert(QStringLiteral("helper_binaries"), breadHelperBinariesStatus());
  out.insert(QStringLiteral("vulkan_layer"), breadVulkanLayerStatus());
  return out;
}
}    // namespace

LiveCapture *MainWindow::breadAttachLocalIdent(uint32_t ident)
{
  if(ident == 0)
    return nullptr;
  for(LiveCapture *live : m_LiveCaptures)
    if(live && live->IsLocalCapture() && live->RemoteIdent() == ident)
      return live;

  LiveCapture *live = new LiveCapture(m_Ctx, QString(), QString(), ident, this, this);
  ShowLiveCapture(live);

  CaptureContext &ctx = static_cast<CaptureContext &>(m_Ctx);
  if(ctx.HasApiMonitorWindow())
    ctx.GetApiMonitorWindow()->SetTargetConnection(live);
  return live;
}

int MainWindow::breadDiscoverLocalTargets(QJsonArray *attachedTargets)
{
  int newlyAttached = 0;
#if defined(Q_OS_WIN32)
  QSet<uint32_t> existingIdents;
  for(LiveCapture *live : m_LiveCaptures)
    if(live && live->IsLocalCapture())
      existingIdents.insert(live->RemoteIdent());

  // Enumerate all active local target control ports.
  uint32_t nextIdent = 0;
  for(int guard = 0; guard < 16; ++guard)
  {
    nextIdent = RENDERDOC_EnumerateRemoteTargets(rdcstr(), nextIdent);
    if(nextIdent == 0)
      break;
    if(!existingIdents.contains(nextIdent))
    {
      LiveCapture *live = breadAttachLocalIdent(nextIdent);
      if(live)
      {
        existingIdents.insert(nextIdent);
        newlyAttached++;
        if(attachedTargets)
          attachedTargets->append(live->BreadCaptureStatus());
      }
    }
  }

  // Also attach to any child processes reported by existing LiveCapture sessions.
  const QList<LiveCapture *> currentLives = m_LiveCaptures;
  for(LiveCapture *live : currentLives)
  {
    if(!live || !live->IsLocalCapture())
      continue;
    const rdcarray<uint32_t> children = live->GetChildProcesses();
    for(uint32_t childPid : children)
    {
      bool alreadyTracked = false;
      for(LiveCapture *existing : m_LiveCaptures)
        if(existing && existing->IsLocalCapture() && existing->TargetPID() == childPid)
          alreadyTracked = true;
      if(!alreadyTracked)
      {
        ICaptureConnection *childConn = live->ConnectToChild(childPid);
        if(childConn)
        {
          LiveCapture *childLive = qobject_cast<LiveCapture *>(childConn->Widget());
          if(childLive)
          {
            newlyAttached++;
            if(attachedTargets)
              attachedTargets->append(childLive->BreadCaptureStatus());
          }
        }
      }
    }
  }
#else
  (void)attachedTargets;
#endif
  return newlyAttached;
}

void MainWindow::breadPollCaptureAutomation()
{
#if defined(Q_OS_WIN32)
  // Auto-discover any targets connected via global hook or child-process hooking.
  if(RENDERDOC_IsGlobalHookActive() || m_BreadWatcher.active)
    breadDiscoverLocalTargets(nullptr);

  if(m_BreadWatcher.active && !m_BreadWatcher.matchPatterns.isEmpty())
  {
    const qint64 selfPid = qApp->applicationPid();
    const QProcessList procs = QProcessInfo::enumerate();
    for(const QProcessInfo &proc : procs)
    {
      const uint32_t pid = proc.pid();
      if(pid == 0 || qint64(pid) == selfPid)
        continue;
      if(m_BreadWatcher.baselinePids.contains(pid) || m_BreadWatcher.attemptedPids.contains(pid))
        continue;

      const QString lowerName = proc.name().toLower();
      bool matched = false;
      for(const QString &pattern : m_BreadWatcher.matchPatterns)
      {
        if(!pattern.isEmpty() && lowerName.contains(pattern))
        {
          matched = true;
          break;
        }
      }
      if(!matched)
        continue;

      m_BreadWatcher.attemptedPids.insert(pid);
      m_BreadWatcher.attempts++;

      setCoreStringSetting("Inject_Method", m_BreadWatcher.injectMethod);
      setCoreStringSetting("Inject_CustomDLLPath", m_BreadWatcher.customDll);

      const QString captureFile = m_Ctx.TempCaptureFilename(QFileInfo(proc.name()).baseName());
      const ExecuteResult res = RENDERDOC_InjectIntoProcess(
          pid, m_BreadWatcher.env, captureFile, m_BreadWatcher.options, false);
      if(res.result.code == ResultCode::Succeeded && res.ident != 0)
      {
        m_BreadWatcher.injectedPids.append(pid);
        m_BreadWatcher.lastError.clear();
        LiveCapture *live = breadAttachLocalIdent(res.ident);
        if(live)
          m_BreadWatcher.lastTargetId = live->BreadTargetId();
      }
      else
      {
        m_BreadWatcher.lastError =
            QStringLiteral("PID %1 (%2): %3")
                .arg(pid)
                .arg(proc.name(), QString(res.result.Message()));
      }
    }
  }

  if(!m_BreadWatcher.active && !RENDERDOC_IsGlobalHookActive() && m_BreadCaptureWatchTimer)
    m_BreadCaptureWatchTimer->stop();
#endif
}

QString MainWindow::breadLiveCaptureStatus() const
{
  QJsonArray targets;
#if defined(Q_OS_WIN32)
  const bool supported = true;
  for(LiveCapture *live : m_LiveCaptures)
    if(live->IsLocalCapture())
      targets.append(live->BreadCaptureStatus());
#else
  const bool supported = false;
#endif

  QJsonArray injectedPids;
  for(uint32_t pid : m_BreadWatcher.injectedPids)
    injectedPids.append(double(pid));
  QJsonArray patterns;
  for(const QString &p : m_BreadWatcher.matchPatterns)
    patterns.append(p);

  const QJsonObject watcherObj{
      {QStringLiteral("active"), m_BreadWatcher.active},
      {QStringLiteral("match_patterns"), patterns},
      {QStringLiteral("inject_method"), m_BreadWatcher.injectMethod},
      {QStringLiteral("attempts"), m_BreadWatcher.attempts},
      {QStringLiteral("injected_pids"), injectedPids},
      {QStringLiteral("last_target_id"), m_BreadWatcher.lastTargetId},
      {QStringLiteral("last_error"), m_BreadWatcher.lastError},
  };

  const QJsonObject globalHookObj{
      {QStringLiteral("active"), RENDERDOC_IsGlobalHookActive()},
      {QStringLiteral("owned_by_bread"), m_BreadGlobalHookOwned},
      {QStringLiteral("mode"), m_BreadGlobalHookMode},
      {QStringLiteral("match_pattern"), m_BreadGlobalHookMatch},
  };

  return QString::fromUtf8(
      QJsonDocument(QJsonObject{{QStringLiteral("supported"), supported},
                                {QStringLiteral("is_admin"), IsRunningAsAdmin()},
                                {QStringLiteral("global_hook"), globalHookObj},
                                {QStringLiteral("process_watcher"), watcherObj},
                                {QStringLiteral("targets"), targets}})
          .toJson(QJsonDocument::Compact));
}

void MainWindow::setBreadLiveCaptureRequest(const QString &request)
{
  const QJsonObject params = QJsonDocument::fromJson(request.toUtf8()).object();
  const QString targetId = params.value(QStringLiteral("target_id")).toString();
  const int frameCount = params.value(QStringLiteral("frame_count")).toInt();
  // i18n-ignore: machine-readable request result and rejection codes for the live capture bridge.
  QJsonObject result{{QStringLiteral("status"), QStringLiteral("rejected")},
                     {QStringLiteral("target_id"), targetId},
                     {QStringLiteral("frame_count"), frameCount}};
#if defined(Q_OS_WIN32)
  LiveCapture *matched = nullptr;
  for(LiveCapture *live : m_LiveCaptures)
  {
    if(live->IsLocalCapture() && live->BreadTargetId() == targetId)
    {
      matched = live;
      break;
    }
  }
  if(!matched)
    result.insert(QStringLiteral("reason"), QStringLiteral("capture-target-not-found"));
  else if(QApplication::activeModalWidget())
    result.insert(QStringLiteral("reason"), QStringLiteral("application-dialog-open"));
  else
    result = matched->RequestBreadFrameCapture(frameCount);
#else
  result.insert(QStringLiteral("reason"), QStringLiteral("unsupported-platform"));
#endif
  m_BreadLiveCaptureRequestResult =
      QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
}

void MainWindow::setBreadCaptureAction(const QString &request)
{
  const QJsonObject params = QJsonDocument::fromJson(request.toUtf8()).object();
  const QString action = params.value(QStringLiteral("action")).toString().trimmed();
  QJsonObject result{{QStringLiteral("action"), action},
                     {QStringLiteral("status"), QStringLiteral("rejected")}};

#if !defined(Q_OS_WIN32)
  result.insert(QStringLiteral("reason"), QStringLiteral("unsupported-platform"));
  m_BreadCaptureActionResult =
      QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
  return;
#else
  auto ensureWatchTimer = [this]() {
    if(!m_BreadCaptureWatchTimer)
    {
      m_BreadCaptureWatchTimer = new QTimer(this);
      QObject::connect(m_BreadCaptureWatchTimer, &QTimer::timeout, this,
                       &MainWindow::breadPollCaptureAutomation);
    }
    if(!m_BreadCaptureWatchTimer->isActive())
      m_BreadCaptureWatchTimer->start(250);
  };

  if(action == QStringLiteral("inspect_target_executable"))
  {
    const QString exePath = params.value(QStringLiteral("exe_path")).toString();
    result = inspectTargetExecutableInfo(exePath);
    result.insert(QStringLiteral("action"), action);
    result.insert(QStringLiteral("status"),
                  result.value(QStringLiteral("exists")).toBool() ? QStringLiteral("ok")
                                                                  : QStringLiteral("not-found"));
  }
  else if(action == QStringLiteral("list_running_processes"))
  {
    const QString filter = params.value(QStringLiteral("filter")).toString().trimmed().toLower();
    const qint64 selfPid = qApp->applicationPid();
    const QProcessList procs = QProcessInfo::enumerate();
    QJsonArray list;
    for(const QProcessInfo &proc : procs)
    {
      if(qint64(proc.pid()) == selfPid)
        continue;
      if(!filter.isEmpty() && !proc.name().toLower().contains(filter) &&
         !proc.windowTitle().toLower().contains(filter))
        continue;
      list.append(QJsonObject{{QStringLiteral("pid"), double(proc.pid())},
                              {QStringLiteral("name"), proc.name()},
                              {QStringLiteral("window_title"), proc.windowTitle()}});
    }
    result.insert(QStringLiteral("status"), QStringLiteral("ok"));
    result.insert(QStringLiteral("processes"), list);
  }
  else if(action == QStringLiteral("launch_and_inject"))
  {
    QString exe = params.value(QStringLiteral("exe_path")).toString().trimmed();
    if(exe.startsWith(QLatin1Char('"')) && exe.endsWith(QLatin1Char('"')) && exe.length() > 2)
      exe = exe.mid(1, exe.length() - 2);
    const QFileInfo fi(exe);
    if(exe.isEmpty() || !fi.exists() || !fi.isFile())
    {
      result.insert(QStringLiteral("reason"), QStringLiteral("executable-not-found"));
      result.insert(QStringLiteral("exe_path"), exe);
    }
    else
    {
      QString workingDir = params.value(QStringLiteral("working_dir")).toString().trimmed();
      if(workingDir.isEmpty())
        workingDir = fi.absolutePath();
      const QString cmdLine = params.value(QStringLiteral("cmd_line")).toString();
      const QString injectMethod =
          params.value(QStringLiteral("inject_method")).toString(QStringLiteral("auto")).trimmed();
      const QString customDll = params.value(QStringLiteral("custom_dll")).toString().trimmed();
      const CaptureOptions opts =
          parseBreadCaptureOptions(params.value(QStringLiteral("capture_options")).toObject());
      const rdcarray<EnvironmentModification> env =
          parseBreadEnvMods(params.value(QStringLiteral("env")).toArray());

      setCoreStringSetting("Inject_Method", injectMethod);
      setCoreStringSetting("Inject_CustomDLLPath", customDll);

      const QString captureFile = m_Ctx.TempCaptureFilename(fi.baseName());
      ExecuteResult ret = {};
      LambdaThread *th = new LambdaThread([this, exe, workingDir, cmdLine, env, captureFile, opts,
                                           &ret]() {
        ret = m_Ctx.Replay().ExecuteAndInject(exe, workingDir, cmdLine, env, captureFile, opts);
      });
      th->setName(lit("BreadExecuteAndInject"));    // i18n-ignore: worker thread name
      th->start();
      while(th->isRunning())
      {
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 20);
        th->wait(20);
      }
      th->deleteLater();

      result.insert(QStringLiteral("exe_path"), QDir::toNativeSeparators(fi.absoluteFilePath()));
      result.insert(QStringLiteral("working_dir"), QDir::toNativeSeparators(workingDir));
      result.insert(QStringLiteral("inject_method"), injectMethod);
      result.insert(QStringLiteral("is_admin"), IsRunningAsAdmin());
      result.insert(QStringLiteral("result_code"), QString(ToStr(ret.result.code)));

      if(ret.result.code != ResultCode::Succeeded || ret.ident == 0)
      {
        result.insert(QStringLiteral("status"), QStringLiteral("failed"));
        result.insert(QStringLiteral("error_message"), QString(ret.result.Message()));
        result.insert(QStringLiteral("recent_log_tail"), readRecentLogTail(60));
      }
      else
      {
        LiveCapture *live = breadAttachLocalIdent(ret.ident);
        const int queueFrame = params.value(QStringLiteral("queue_frame")).toInt(-1);
        const int numFrames = params.value(QStringLiteral("num_frames")).toInt(0);
        if(live && queueFrame >= 0 && numFrames > 0)
          live->QueueCapture(queueFrame, numFrames);

        result.insert(QStringLiteral("status"), QStringLiteral("launched"));
        result.insert(QStringLiteral("ident"), double(ret.ident));
        if(live)
        {
          result.insert(QStringLiteral("target_id"), live->BreadTargetId());
          result.insert(QStringLiteral("target"), live->BreadCaptureStatus());
        }
        if(opts.hookIntoChildren)
          ensureWatchTimer();
      }
    }
  }
  else if(action == QStringLiteral("inject_into_process"))
  {
    const uint32_t pid = uint32_t(params.value(QStringLiteral("pid")).toInt(0));
    const QString name =
        params.value(QStringLiteral("name")).toString(QStringLiteral("target")).trimmed();
    const QString injectMethod =
        params.value(QStringLiteral("inject_method")).toString(QStringLiteral("auto")).trimmed();
    const QString customDll = params.value(QStringLiteral("custom_dll")).toString().trimmed();
    const CaptureOptions opts =
        parseBreadCaptureOptions(params.value(QStringLiteral("capture_options")).toObject());
    const rdcarray<EnvironmentModification> env =
        parseBreadEnvMods(params.value(QStringLiteral("env")).toArray());

    if(pid == 0 || qint64(pid) == qApp->applicationPid())
    {
      result.insert(QStringLiteral("reason"), QStringLiteral("invalid-pid"));
    }
    else
    {
      setCoreStringSetting("Inject_Method", injectMethod);
      setCoreStringSetting("Inject_CustomDLLPath", customDll);

      const QString captureFile = m_Ctx.TempCaptureFilename(QFileInfo(name).baseName());
      ExecuteResult ret = {};
      LambdaThread *th = new LambdaThread([pid, env, captureFile, opts, &ret]() {
        ret = RENDERDOC_InjectIntoProcess(pid, env, captureFile, opts, false);
      });
      th->setName(lit("BreadInjectIntoProcess"));    // i18n-ignore: worker thread name
      th->start();
      while(th->isRunning())
      {
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 20);
        th->wait(20);
      }
      th->deleteLater();

      result.insert(QStringLiteral("pid"), double(pid));
      result.insert(QStringLiteral("inject_method"), injectMethod);
      result.insert(QStringLiteral("is_admin"), IsRunningAsAdmin());
      result.insert(QStringLiteral("result_code"), QString(ToStr(ret.result.code)));

      if(ret.result.code != ResultCode::Succeeded || ret.ident == 0)
      {
        result.insert(QStringLiteral("status"), QStringLiteral("failed"));
        result.insert(QStringLiteral("error_message"), QString(ret.result.Message()));
        result.insert(QStringLiteral("recent_log_tail"), readRecentLogTail(60));
      }
      else
      {
        LiveCapture *live = breadAttachLocalIdent(ret.ident);
        result.insert(QStringLiteral("status"), QStringLiteral("injected"));
        result.insert(QStringLiteral("ident"), double(ret.ident));
        if(live)
        {
          result.insert(QStringLiteral("target_id"), live->BreadTargetId());
          result.insert(QStringLiteral("target"), live->BreadCaptureStatus());
        }
      }
    }
  }
  else if(action == QStringLiteral("start_global_hook"))
  {
    const QString matchPattern = params.value(QStringLiteral("match_pattern")).toString().trimmed();
    const QString hookMode =
        params.value(QStringLiteral("hook_mode")).toString(QStringLiteral("auto")).trimmed();
    const QString customDll = params.value(QStringLiteral("custom_dll")).toString().trimmed();
    const CaptureOptions opts =
        parseBreadCaptureOptions(params.value(QStringLiteral("capture_options")).toObject());

    if(matchPattern.length() < 4)
    {
      result.insert(QStringLiteral("reason"), QStringLiteral("match-pattern-too-short"));
    }
    else
    {
      if(RENDERDOC_IsGlobalHookActive())
        RENDERDOC_StopGlobalHook();

      setCoreStringSetting("Inject_GlobalHookMode", hookMode);
      setCoreStringSetting("Inject_CustomDLLPath", customDll);

      const QString captureFile = m_Ctx.TempCaptureFilename(QFileInfo(matchPattern).baseName());
      const ResultDetails details = RENDERDOC_StartGlobalHook(matchPattern, captureFile, opts);
      result.insert(QStringLiteral("match_pattern"), matchPattern);
      result.insert(QStringLiteral("hook_mode"), hookMode);
      result.insert(QStringLiteral("is_admin"), IsRunningAsAdmin());
      result.insert(QStringLiteral("result_code"), QString(ToStr(details.code)));
      if(details.code != ResultCode::Succeeded)
      {
        result.insert(QStringLiteral("status"), QStringLiteral("failed"));
        result.insert(QStringLiteral("error_message"), QString(details.Message()));
        result.insert(QStringLiteral("recent_log_tail"), readRecentLogTail(60));
      }
      else
      {
        m_BreadGlobalHookOwned = true;
        m_BreadGlobalHookMode = hookMode;
        m_BreadGlobalHookMatch = matchPattern;
        ensureWatchTimer();
        result.insert(QStringLiteral("status"), QStringLiteral("armed"));
        result.insert(QStringLiteral("active"), RENDERDOC_IsGlobalHookActive());
      }
    }
  }
  else if(action == QStringLiteral("stop_global_hook"))
  {
    if(RENDERDOC_IsGlobalHookActive())
      RENDERDOC_StopGlobalHook();
    m_BreadGlobalHookOwned = false;
    m_BreadGlobalHookMode.clear();
    m_BreadGlobalHookMatch.clear();
    result.insert(QStringLiteral("status"), QStringLiteral("stopped"));
    result.insert(QStringLiteral("active"), RENDERDOC_IsGlobalHookActive());
  }
  else if(action == QStringLiteral("start_process_watcher"))
  {
    QStringList patterns;
    const QJsonArray arr = params.value(QStringLiteral("match_patterns")).toArray();
    for(const QJsonValue &v : arr)
    {
      const QString s = v.toString().trimmed().toLower();
      if(s.length() >= 3)
        patterns.append(s);
    }
    const QString single = params.value(QStringLiteral("match_pattern")).toString().trimmed().toLower();
    if(single.length() >= 3 && !patterns.contains(single))
      patterns.append(single);

    if(patterns.isEmpty())
    {
      result.insert(QStringLiteral("reason"), QStringLiteral("missing-match-pattern"));
    }
    else
    {
      m_BreadWatcher = BreadProcessWatcherState();
      m_BreadWatcher.active = true;
      m_BreadWatcher.matchPatterns = patterns;
      m_BreadWatcher.injectMethod =
          params.value(QStringLiteral("inject_method")).toString(QStringLiteral("auto")).trimmed();
      m_BreadWatcher.customDll = params.value(QStringLiteral("custom_dll")).toString().trimmed();
      m_BreadWatcher.options =
          parseBreadCaptureOptions(params.value(QStringLiteral("capture_options")).toObject());
      m_BreadWatcher.env = parseBreadEnvMods(params.value(QStringLiteral("env")).toArray());

      const bool includeExisting = params.value(QStringLiteral("include_existing")).toBool(false);
      if(!includeExisting)
      {
        const QProcessList procs = QProcessInfo::enumerate();
        for(const QProcessInfo &p : procs)
          m_BreadWatcher.baselinePids.insert(p.pid());
      }

      // Optionally launch a launcher executable or launcher URI (e.g. steam://rungameid/...).
      const QString launcherUri = params.value(QStringLiteral("launcher_uri")).toString().trimmed();
      const QString launcherPath =
          params.value(QStringLiteral("launcher_path")).toString().trimmed();
      const QString launcherArgs =
          params.value(QStringLiteral("launcher_args")).toString().trimmed();
      bool launcherStarted = false;
      QString launcherNote;
      if(!launcherUri.isEmpty())
      {
        launcherStarted = QDesktopServices::openUrl(QUrl(launcherUri));
        launcherNote = launcherStarted ? QStringLiteral("opened-uri")
                                       : QStringLiteral("failed-to-open-uri");
      }
      else if(!launcherPath.isEmpty())
      {
        QFileInfo lfi(launcherPath);
        if(lfi.exists() && lfi.isFile())
        {
          QStringList argList;
          if(!launcherArgs.isEmpty())
          {
            QString cur;
            bool inQuotes = false;
            for(int ci = 0; ci < launcherArgs.size(); ++ci)
            {
              const QChar ch = launcherArgs[ci];
              if(ch == QLatin1Char('"'))
              {
                inQuotes = !inQuotes;
              }
              else if(ch.isSpace() && !inQuotes)
              {
                if(!cur.isEmpty())
                {
                  argList << cur;
                  cur.clear();
                }
              }
              else
              {
                cur.append(ch);
              }
            }
            if(!cur.isEmpty())
              argList << cur;
          }
          launcherStarted =
              QProcess::startDetached(lfi.absoluteFilePath(), argList, lfi.absolutePath());
          launcherNote = launcherStarted ? QStringLiteral("launched-detached")
                                         : QStringLiteral("failed-to-launch");
        }
        else
        {
          launcherNote = QStringLiteral("launcher-not-found");
        }
      }

      ensureWatchTimer();
      result.insert(QStringLiteral("status"), QStringLiteral("watching"));
      result.insert(QStringLiteral("match_patterns"),
                    QJsonArray::fromStringList(m_BreadWatcher.matchPatterns));
      result.insert(QStringLiteral("inject_method"), m_BreadWatcher.injectMethod);
      result.insert(QStringLiteral("launcher_started"), launcherStarted);
      if(!launcherNote.isEmpty())
        result.insert(QStringLiteral("launcher_note"), launcherNote);
    }
  }
  else if(action == QStringLiteral("stop_process_watcher"))
  {
    m_BreadWatcher.active = false;
    if(!RENDERDOC_IsGlobalHookActive() && m_BreadCaptureWatchTimer)
      m_BreadCaptureWatchTimer->stop();
    result.insert(QStringLiteral("status"), QStringLiteral("stopped"));
  }
  else if(action == QStringLiteral("discover_and_attach_targets"))
  {
    QJsonArray attached;
    const int count = breadDiscoverLocalTargets(&attached);
    result.insert(QStringLiteral("status"), QStringLiteral("ok"));
    result.insert(QStringLiteral("newly_attached_count"), count);
    result.insert(QStringLiteral("newly_attached"), attached);
    QJsonArray allTargets;
    for(LiveCapture *live : m_LiveCaptures)
      if(live && live->IsLocalCapture())
        allTargets.append(live->BreadCaptureStatus());
    result.insert(QStringLiteral("targets"), allTargets);
  }
  else if(action == QStringLiteral("terminate_target_process"))
  {
    uint32_t pid = uint32_t(params.value(QStringLiteral("pid")).toInt(0));
    const QString targetId = params.value(QStringLiteral("target_id")).toString().trimmed();
    const bool force = params.value(QStringLiteral("force")).toBool(false);

    if(pid == 0 && !targetId.isEmpty())
    {
      for(LiveCapture *live : m_LiveCaptures)
      {
        if(live && live->IsLocalCapture() && live->BreadTargetId() == targetId)
        {
          pid = live->TargetPID();
          break;
        }
      }
    }

    if(pid == 0 || qint64(pid) == qApp->applicationPid())
    {
      result.insert(QStringLiteral("reason"), QStringLiteral("invalid-target-pid"));
    }
    else
    {
      QString procName;
      for(const QProcessInfo &p : QProcessInfo::enumerate())
      {
        if(p.pid() == pid)
        {
          procName = p.name().toLower();
          break;
        }
      }
      static const QSet<QString> protectedNames = {
          QStringLiteral("system"),      QStringLiteral("smss.exe"),
          QStringLiteral("csrss.exe"),   QStringLiteral("wininit.exe"),
          QStringLiteral("winlogon.exe"), QStringLiteral("services.exe"),
          QStringLiteral("lsass.exe"),   QStringLiteral("svchost.exe"),
          QStringLiteral("dwm.exe"),     QStringLiteral("explorer.exe"),
          QStringLiteral("breadultra.exe"), QStringLiteral("breadultra.exe"),
      };
      if(protectedNames.contains(procName))
      {
        result.insert(QStringLiteral("reason"), QStringLiteral("protected-system-process"));
        result.insert(QStringLiteral("process_name"), procName);
      }
      else
      {
        HANDLE hProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        if(!hProc)
        {
          DWORD err = GetLastError();
          result.insert(QStringLiteral("status"), QStringLiteral("failed"));
          result.insert(QStringLiteral("win32_error"), double(err));
          result.insert(QStringLiteral("error_message"),
                        QStringLiteral("OpenProcess failed with Win32 error %1").arg(err));
        }
        else
        {
          bool exited = false;
          if(!force)
          {
            // Try graceful WM_CLOSE to top-level windows of this PID first.
            struct CloseCtx
            {
              DWORD pid;
            } closeCtx = {pid};
            EnumWindows(
                [](HWND hwnd, LPARAM lParam) -> BOOL {
                  DWORD wndPid = 0;
                  GetWindowThreadProcessId(hwnd, &wndPid);
                  if(wndPid == reinterpret_cast<CloseCtx *>(lParam)->pid)
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                  return TRUE;
                },
                reinterpret_cast<LPARAM>(&closeCtx));
            exited = (WaitForSingleObject(hProc, 1500) == WAIT_OBJECT_0);
          }
          if(!exited)
          {
            if(TerminateProcess(hProc, 0))
              exited = (WaitForSingleObject(hProc, 3000) == WAIT_OBJECT_0);
          }
          CloseHandle(hProc);
          result.insert(QStringLiteral("pid"), double(pid));
          result.insert(QStringLiteral("process_name"), procName);
          result.insert(QStringLiteral("status"),
                        exited ? QStringLiteral("terminated") : QStringLiteral("failed"));
        }
      }
    }
  }
  else if(action == QStringLiteral("get_injection_diagnostics"))
  {
    const int maxLines = params.value(QStringLiteral("max_lines")).toInt(80);
    result.insert(QStringLiteral("status"), QStringLiteral("ok"));
    result.insert(QStringLiteral("is_admin"), IsRunningAsAdmin());
    result.insert(QStringLiteral("log_file"), QString::fromUtf8(RENDERDOC_GetLogFile()));
    result.insert(QStringLiteral("recent_log_tail"), readRecentLogTail(maxLines));
    result.insert(QStringLiteral("helper_binaries"), breadHelperBinariesStatus());
    result.insert(QStringLiteral("vulkan_layer"), breadVulkanLayerStatus());
    result.insert(QStringLiteral("global_hook_active"), RENDERDOC_IsGlobalHookActive());
    result.insert(QStringLiteral("global_hook_mode"), m_BreadGlobalHookMode);
    result.insert(QStringLiteral("global_hook_match"), m_BreadGlobalHookMatch);
    result.insert(QStringLiteral("watcher_active"), m_BreadWatcher.active);
    result.insert(QStringLiteral("watcher_attempts"), m_BreadWatcher.attempts);
    result.insert(QStringLiteral("watcher_last_error"), m_BreadWatcher.lastError);
    QJsonArray targets;
    for(LiveCapture *live : m_LiveCaptures)
      if(live && live->IsLocalCapture())
        targets.append(live->BreadCaptureStatus());
    result.insert(QStringLiteral("targets"), targets);
  }
  else
  {
    result.insert(QStringLiteral("reason"), QStringLiteral("unknown-action"));
  }

  m_BreadCaptureActionResult =
      QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
#endif
}

QMenu *MainWindow::GetBaseMenu(WindowMenu base, rdcstr name, bool showExtensionIcon)
{
  switch(base)
  {
    case WindowMenu::File: return ui->menu_File;
    case WindowMenu::Window: return ui->menu_Window;
    case WindowMenu::Tools: return ui->menu_Tools;
    case WindowMenu::Help: return ui->menu_Help;
    case WindowMenu::NewMenu: break;
    default: return NULL;
  }

  // new menu. See if we have one for name already. If not, create a new one and add it to the menu
  // bar.
  for(QAction *m : ui->menuBar->actions())
  {
    // if it has an object name it's a built-in, ignore it.
    if(!m->objectName().isEmpty())
      continue;

    if(m->text() == name)
      return m->menu();
  }

  // no existing menu, add a new one
  QMenu *menu = new QMenu(name, this);
  if(showExtensionIcon)
    menu->setIcon(Icons::plugin());
  ui->menuBar->insertMenu(ui->menu_Help->menuAction(), menu);
  return menu;
}

QList<QAction *> MainWindow::GetMenuActions()
{
  return ui->menuBar->actions();
}

ToolWindowManager *MainWindow::mainToolManager()
{
  return ui->toolWindowManager;
}

ToolWindowManager::AreaReference MainWindow::mainToolArea()
{
  // bit of a hack. Maybe the ToolWindowManager should track this?
  // Try and identify where to add new windows, by searching a
  // priority list of other windows to use their area
  if(m_Ctx.HasTextureViewer() &&
     ui->toolWindowManager->toolWindows().contains(m_Ctx.GetTextureViewer()->Widget()))
    return ToolWindowManager::AreaReference(
        ToolWindowManager::AddTo, ui->toolWindowManager->areaOf(m_Ctx.GetTextureViewer()->Widget()));
  else if(m_Ctx.HasPipelineViewer() &&
          ui->toolWindowManager->toolWindows().contains(m_Ctx.GetPipelineViewer()->Widget()))
    return ToolWindowManager::AreaReference(
        ToolWindowManager::AddTo, ui->toolWindowManager->areaOf(m_Ctx.GetPipelineViewer()->Widget()));
  else if(m_Ctx.HasMeshPreview() &&
          ui->toolWindowManager->toolWindows().contains(m_Ctx.GetMeshPreview()->Widget()))
    return ToolWindowManager::AreaReference(
        ToolWindowManager::AddTo, ui->toolWindowManager->areaOf(m_Ctx.GetMeshPreview()->Widget()));
  else if(m_Ctx.HasCaptureDialog() &&
          ui->toolWindowManager->toolWindows().contains(m_Ctx.GetCaptureDialog()->Widget()))
    return ToolWindowManager::AreaReference(
        ToolWindowManager::AddTo, ui->toolWindowManager->areaOf(m_Ctx.GetCaptureDialog()->Widget()));

  // if all else fails just add to the last place we placed something.
  return ToolWindowManager::AreaReference(ToolWindowManager::LastUsedArea);
}

ToolWindowManager::AreaReference MainWindow::leftToolArea()
{
  // see mainToolArea()
  if(m_Ctx.HasTextureViewer() &&
     ui->toolWindowManager->toolWindows().contains(m_Ctx.GetTextureViewer()->Widget()))
    return ToolWindowManager::AreaReference(
        ToolWindowManager::LeftOf, ui->toolWindowManager->areaOf(m_Ctx.GetTextureViewer()->Widget()));
  else if(m_Ctx.HasPipelineViewer() &&
          ui->toolWindowManager->toolWindows().contains(m_Ctx.GetPipelineViewer()->Widget()))
    return ToolWindowManager::AreaReference(
        ToolWindowManager::LeftOf,
        ui->toolWindowManager->areaOf(m_Ctx.GetPipelineViewer()->Widget()));
  else if(m_Ctx.HasCaptureDialog() &&
          ui->toolWindowManager->toolWindows().contains(m_Ctx.GetCaptureDialog()->Widget()))
    return ToolWindowManager::AreaReference(
        ToolWindowManager::LeftOf, ui->toolWindowManager->areaOf(m_Ctx.GetCaptureDialog()->Widget()));

  return ToolWindowManager::AreaReference(ToolWindowManager::LastUsedArea);
}

void MainWindow::BringToFront()
{
  // un-minimise if necessary
  setWindowState(windowState() & ~Qt::WindowMinimized);
  show();
  raise();
  activateWindow();
}

void MainWindow::LoadInitialLayout()
{
  if(!LoadLayout(0))
    ResetFactoryLayout();
}

void MainWindow::ResetFactoryLayout()
{
  CaptureContext &ctx = static_cast<CaptureContext &>(m_Ctx);
  ToolWindowManager *manager = ui->toolWindowManager;
  const QList<QWidget *> tools = manager->toolWindows();
  QList<QWidget *> previouslyDocked;
  for(QWidget *tool : tools)
  {
    if(manager->areaOf(tool))
      previouslyDocked.append(tool);
  }
  // Detach tabs without closing their widgets, including editors with unsaved state.
  manager->moveToolWindows(previouslyDocked, ToolWindowManager::NoArea);
  auto dock = [manager, &tools](QWidget *tool, const ToolWindowManager::AreaReference &area,
                                ToolWindowManager::ToolWindowProperty properties =
                                    ToolWindowManager::ToolWindowProperty(0)) {
    if(tools.contains(tool))
    {
      manager->moveToolWindow(tool, area);
      manager->setToolWindowProperties(tool, properties);
    }
    else
    {
      manager->addToolWindow(tool, area, properties);
    }
  };

  QWidget *eventBrowser = m_Ctx.GetEventBrowser()->Widget();

  dock(eventBrowser, ToolWindowManager::EmptySpace);

  QWidget *textureViewer = m_Ctx.GetTextureViewer()->Widget();

  dock(textureViewer,
       ToolWindowManager::AreaReference(ToolWindowManager::RightOf,
                                        ui->toolWindowManager->areaOf(eventBrowser), 0.75f));

  QWidget *pipe = m_Ctx.GetPipelineViewer()->Widget();

  dock(pipe, ToolWindowManager::AreaReference(ToolWindowManager::AddTo,
                                              ui->toolWindowManager->areaOf(textureViewer)));

  QWidget *mesh = m_Ctx.GetMeshPreview()->Widget();

  dock(mesh, ToolWindowManager::AreaReference(ToolWindowManager::AddTo,
                                              ui->toolWindowManager->areaOf(textureViewer)));

  QWidget *capDialog = m_Ctx.GetCaptureDialog()->Widget();

  dock(capDialog, ToolWindowManager::AreaReference(ToolWindowManager::AddTo,
                                                   ui->toolWindowManager->areaOf(textureViewer)));

  QWidget *bookmarksView = ctx.GetBookmarksView();

  dock(bookmarksView,
       ToolWindowManager::AreaReference(ToolWindowManager::BottomOf,
                                        ui->toolWindowManager->areaOf(eventBrowser), 0.45f));

  QWidget *apiInspector = m_Ctx.GetAPIInspector()->Widget();

  dock(apiInspector, ToolWindowManager::AreaReference(
                         ToolWindowManager::AddTo, ui->toolWindowManager->areaOf(bookmarksView)));
  ToolWindowManager::raiseToolWindow(bookmarksView);

  QWidget *annotationViewer = m_Ctx.GetAnnotationViewer()->Widget();
  dock(annotationViewer, ToolWindowManager::AreaReference(
                             ToolWindowManager::AddTo, ui->toolWindowManager->areaOf(bookmarksView)));
  ToolWindowManager::raiseToolWindow(bookmarksView);

  for(QWidget *tool : {m_Ctx.GetResourceInspector()->Widget(), m_Ctx.GetPythonShell()->Widget()})
    dock(tool, ToolWindowManager::AreaReference(ToolWindowManager::AddTo,
                                                ui->toolWindowManager->areaOf(textureViewer)));
  QWidget *frameFlow = NULL;
  for(QWidget *tool : tools)
  {
    // i18n-ignore: stable first-party dock identity stored in layout files.
    if(tool->objectName() == lit("breadFrameRenderFlow"))
    {
      frameFlow = tool;
      break;
    }
  }
  dock(frameFlow ? frameFlow : CreateFrameRenderFlowPlaceholder(),
       ToolWindowManager::AreaReference(ToolWindowManager::AddTo,
                                        ui->toolWindowManager->areaOf(textureViewer)));
  ToolWindowManager::raiseToolWindow(textureViewer);

  dock(ctx.GetAIAssistant()->Widget(),
       ToolWindowManager::AreaReference(ToolWindowManager::RightWindowSide,
                                        ui->toolWindowManager->areaOf(textureViewer), 0.28f),
       ToolWindowManager::HideOnClose);

  QWidget *timelineBar = m_Ctx.GetTimelineBar()->Widget();

  dock(timelineBar,
       ToolWindowManager::AreaReference(ToolWindowManager::TopWindowSide,
                                        ui->toolWindowManager->areaOf(textureViewer), 0.08f));

  for(QWidget *tool : previouslyDocked)
  {
    if(!manager->areaOf(tool))
      manager->moveToolWindow(tool, mainToolArea());
  }
  ToolWindowManager::raiseToolWindow(textureViewer);
  ClampLayoutGeometry();
}

void MainWindow::ClampLayoutGeometry()
{
  if(isMaximized() || isFullScreen() || !QGuiApplication::primaryScreen())
    return;

  QRect desktop;
  for(QScreen *screen : QGuiApplication::screens())
    desktop = desktop.united(screen->availableGeometry());

  // Keep intentional layouts spanning more than one display. Bring an oversized or
  // off-desktop normal window back to an available screen after a topology change.
  if(desktop.contains(frameGeometry()))
    return;
  QScreen *screen = windowHandle() ? windowHandle()->screen() : NULL;
  const QRect available = (screen ? screen : QGuiApplication::primaryScreen())->availableGeometry();
  const QSize frameMargins = frameGeometry().size() - size();
  const QSize target = size().boundedTo(available.size() - frameMargins);
  resize(target);
  move(available.topLeft());
}

bool MainWindow::ErrorReportsAllowed()
{
  return ui->action_Send_Error_Report->isEnabled();
}

void MainWindow::RemoveRecentCapture(const QString &filename)
{
  RemoveRecentFile(m_Ctx.Config().RecentCaptureFiles, filename);

  PopulateRecentCaptureFiles();
}

void MainWindow::recentCaptureFile(const QString &filename)
{
  if(QFileInfo::exists(filename))
  {
    LoadCapture(filename, m_Ctx.Config().DefaultReplayOptions, false, true);
  }
  else
  {
    QMessageBox::StandardButton res =
        RDDialog::question(this, tr("File not found"),
                           tr("File %1 couldn't be found.\nRemove from recent list?").arg(filename));

    if(res == QMessageBox::Yes)
    {
      RemoveRecentCapture(filename);
    }
  }
}

void MainWindow::recentCaptureSetting(const QString &filename)
{
  if(QFileInfo::exists(filename))
  {
    OpenCaptureConfigFile(filename, false);
  }
  else
  {
    QMessageBox::StandardButton res =
        RDDialog::question(this, tr("File not found"),
                           tr("File %1 couldn't be found.\nRemove from recent list?").arg(filename));

    if(res == QMessageBox::Yes)
    {
      m_Ctx.Config().RecentCaptureSettings.removeOne(filename);

      PopulateRecentCaptureSettings();
    }
  }
}

void MainWindow::setProgress(float val)
{
  if(val < 0.0f || val >= 1.0f)
  {
    statusProgress->setVisible(false);
    statusText->setText(QString());
  }
  else
  {
    statusProgress->setVisible(true);
    statusProgress->setMaximum(1000);
    statusProgress->setValue(1000 * val);
  }
}

void MainWindow::setCaptureHasErrors(bool errors)
{
  QString filename = QFileInfo(m_Ctx.GetCaptureFilename()).fileName();
  if(errors)
  {
    const QPixmap &del = Pixmaps::del(this);
    QPixmap empty(del.width(), del.height());
    empty.setDevicePixelRatio(del.devicePixelRatio());
    empty.fill(Qt::transparent);
    statusIcon->setPixmap(m_messageAlternate ? empty : del);

    QString text;
    text = tr("%1 loaded. Capture has %2 issues.").arg(filename).arg(m_Ctx.DebugMessages().size());
    if(m_Ctx.UnreadMessageCount() > 0)
      text += tr(" %1 Unread.").arg(m_Ctx.UnreadMessageCount());
    statusText->setText(text);
  }
  else
  {
    statusIcon->setPixmap(Pixmaps::tick(this));
    statusText->setText(tr("%1 loaded. No problems detected.").arg(filename));
  }
}

void MainWindow::remoteProbe()
{
  if(!m_Ctx.IsCaptureLoaded() && !m_Ctx.IsCaptureLoading())
  {
    m_Ctx.Config().UpdateEnumeratedProtocolDevices();

    // fetch the latest list
    rdcarray<RemoteHost> hosts = m_Ctx.Config().GetRemoteHosts();

    for(RemoteHost &host : hosts)
    {
      // don't mess with a host we're connected to - this is handled anyway
      if(host.IsConnected())
        continue;

      // this will do the bulk of the status checking on this thread without holding any lock, then
      // grab the remote host lock and update the config's host (if it's still there)
      host.CheckStatus();

      // bail as soon as we notice that we're done
      if(!m_RemoteProbeSemaphore.available())
        return;
    }
  }
}

void MainWindow::messageCheck()
{
  if(m_Ctx.IsCaptureLoaded())
  {
    if(m_Ctx.Replay().GetCurrentProcessingTime() >= 1.5f)
    {
      statusProgress->setVisible(true);
      statusProgress->setMaximum(0);
    }
    else
    {
      statusProgress->hide();
    }

    // GetDebugMessages can wait on the driver or a remote server. Do not enqueue another poll until
    // both the replay query and its UI callback have completed.
    if(m_MessageCheckInFlight)
      return;

    m_MessageCheckInFlight = true;
    const uint64_t generation = m_MessageCheckGeneration;

    // i18n-ignore: internal replay command tag used only for coalescing and diagnostics.
    m_Ctx.Replay().AsyncInvoke(lit("mainWindowDebugMessages"),
                               [this, generation](IReplayController *r) {
                                 rdcarray<DebugMessage> msgs;

                                 bool disconnected = false;

                                 if(m_Ctx.Replay().CurrentRemote().IsValid())
                                 {
                                   bool wasRunning =
                                       m_Ctx.Replay().CurrentRemote().IsServerRunning();

                                   m_Ctx.Replay().PingRemote();

                                   if(wasRunning !=
                                      m_Ctx.Replay().CurrentRemote().IsServerRunning())
                                   {
                                     qCritical() << "Remote server disconnected";
                                     disconnected = true;
                                   }

                                   if(!disconnected && wasRunning)
                                     msgs = r->GetDebugMessages();
                                 }
                                 else
                                 {
                                   msgs = r->GetDebugMessages();
                                 }

                                 GUIInvoke::call(this, [this, generation, msgs] {
                                   // Capture close/load invalidates an outstanding poll. In
                                   // particular, an old callback must not add messages to a new
                                   // capture or clear the new capture's in-flight state.
                                   if(generation != m_MessageCheckGeneration)
                                     return;

                                   m_MessageCheckInFlight = false;

                                   if(!m_Ctx.IsCaptureLoaded())
                                     return;

                                   if(m_Ctx.Replay().CurrentRemote().IsValid() &&
                                      !m_Ctx.Replay().CurrentRemote().IsServerRunning())
                                     contextChooser->setIcon(Icons::cross());

                                   if(!msgs.empty())
                                   {
                                     m_Ctx.AddMessages(msgs);
                                   }

                                   if(m_Ctx.UnreadMessageCount() > 0)
                                     m_messageAlternate = !m_messageAlternate;
                                   else
                                     m_messageAlternate = false;

                                   setCaptureHasErrors(!m_Ctx.DebugMessages().empty());
                                 });
                               });
  }
  else if(!m_Ctx.IsCaptureLoaded() && !m_Ctx.IsCaptureLoading())
  {
    if(m_Ctx.Replay().CurrentRemote().IsValid())
      m_Ctx.Replay().PingRemote();

    GUIInvoke::call(this, [this]() {
      if(m_Ctx.Replay().CurrentRemote().IsValid() && !m_Ctx.Replay().CurrentRemote().IsServerRunning())
      {
        contextChooser->setIcon(Icons::cross());
        contextChooser->setText(tr("Replay Context: %1").arg(tr("Local")));
        statusText->setText(
            tr("Remote server disconnected. To attempt to reconnect please select it again."));

        m_Ctx.Replay().DisconnectFromRemoteServer();
      }

      if(m_Ctx.HasCaptureDialog())
        m_Ctx.GetCaptureDialog()->UpdateRemoteHost();
    });
  }
}

void MainWindow::FillRemotesMenu(QMenu *menu, bool includeLocalhost)
{
  menu->clear();

  rdcarray<RemoteHost> hosts = m_Ctx.Config().GetRemoteHosts();

  int idx = 1;

  for(int i = 0; i < hosts.count(); i++)
  {
    RemoteHost host = hosts[i];

    // add localhost at the end, skip invalid hosts
    if(host.IsLocalhost() || !host.IsValid())
      continue;

    QAction *action = new QAction(menu);

    action->setIcon(host.IsServerRunning() && !host.IsVersionMismatch() ? Icons::tick()
                                                                        : Icons::cross());
    if(host.IsConnected())
      action->setText(tr("%1 (Connected)").arg(host.Name()));
    else if(host.IsServerRunning() && host.IsVersionMismatch())
      action->setText(tr("%1 (%2)").arg(host.Name(), host.VersionMismatchError()));
    else if(host.IsServerRunning() && host.IsBusy())
      action->setText(tr("%1 (Busy)").arg(host.Name()));
    else if(host.IsServerRunning())
      action->setText(tr("%1 (Online)").arg(host.Name()));
    else
      action->setText(tr("%1 (Offline)").arg(host.Name()));

    action->setText(lit("%1: %2").arg(idx++).arg(action->text()));

    QObject::connect(action, &QAction::triggered, this, &MainWindow::switchContext);
    action->setData(i);

    // don't allow switching to the connected host
    if(host.IsConnected())
      action->setEnabled(false);

    menu->addAction(action);
  }

  if(includeLocalhost)
  {
    QAction *localContext = new QAction(menu);

    localContext->setText(tr("Local"));
    localContext->setIcon(Icons::house());

    QObject::connect(localContext, &QAction::triggered, this, &MainWindow::switchContext);
    localContext->setData(-1);

    menu->addAction(localContext);
  }
}

void MainWindow::setRemoteHost(int hostIdx)
{
  if(!PromptCloseCapture())
    return;

  // we only want to block once before the initial remoteProbe has happened. After that once we can
  // acquire once, we re-release so the next one can happen
  m_RemoteInitialProbeReady.acquire();
  m_RemoteInitialProbeReady.release();

  rdcarray<RemoteHost> hosts = m_Ctx.Config().GetRemoteHosts();

  RemoteHost host;
  if(hostIdx >= 0 && hostIdx < hosts.count())
    host = hosts[hostIdx];

  bool noToAll = false;

  QList<LiveCapture *> liveCaptures = m_LiveCaptures;

  int unsavedCaps = 0;
  for(LiveCapture *live : liveCaptures)
    unsavedCaps += live->unsavedCaptureCount();

  for(LiveCapture *live : liveCaptures)
  {
    // allow live captures to this host to stay open, that way
    // we can connect to a live capture, then switch into that
    // context
    if(host.IsValid() && live->Hostname() == host.Hostname())
      continue;

    // if the user previously selected 'no to all' in the save prompts below, apply that to all
    // subsequent live captures by skipping the check and unconditionally cleaning all captures
    if(!noToAll)
    {
      if(!live->checkAllowClose(unsavedCaps, noToAll))
        return;
    }

    live->cleanItems();
    live->close();
  }

  m_Ctx.Replay().DisconnectFromRemoteServer();

  if(!host.IsValid())
  {
    contextChooser->setIcon(Icons::house());
    contextChooser->setText(tr("Replay Context: %1").arg(tr("Local")));

    ui->action_Inject_into_Process->setEnabled(true);

    statusText->setText(QString());

    SetTitle();

    if(m_Ctx.HasCaptureDialog())
      m_Ctx.GetCaptureDialog()->UpdateRemoteHost();
  }
  else
  {
    contextChooser->setText(tr("Replay Context: %1").arg(host.Name()));
    contextChooser->setIcon(host.IsServerRunning() ? Icons::connect() : Icons::disconnect());

    // disable until checking is done
    contextChooser->setEnabled(false);

    ui->action_Inject_into_Process->setEnabled(false);

    SetTitle();

    statusText->setText(tr("Checking remote server status..."));

    LambdaThread *th = new LambdaThread([this, h = host]() {
      // make a mutable copy and see if the server is up
      RemoteHost host = h;
      host.CheckStatus();

      if(host.Protocol() && !host.Protocol()->IsSupported(host.Hostname()))
      {
        // check to see if we should warn the user about this unsupported android version.
        GUIInvoke::call(this, [this, host]() {
          QDateTime today = QDateTime::currentDateTimeUtc();
          QDateTime compare = today.addDays(-21);

          if(host.Protocol()->GetProtocolName() == "adb")
          {
            if(compare > m_Ctx.Config().UnsupportedAndroid_LastUpdate)
            {
              RDDialog::critical(
                  this, tr("Unsupported Device Android Version"),
                  tr("This device is older than Android 6.0, the minimum required version for "
                     "RenderDoc.\n\nThis may break or cause unknown problems - use at your own "
                     "risk."));
            }

            m_Ctx.Config().UnsupportedAndroid_LastUpdate = today;
          }
          else
          {
            RDDialog::critical(
                this, tr("Unsupported Device"),
                tr("This device is not able to support RenderDoc. Please consult the documentation "
                   "for this type of device to see what the problem may be."));
          }
        });
      }

      if(host.Protocol() && host.IsVersionMismatch())
      {
        GUIInvoke::blockcall(this, [this, &host]() {
          QMessageBox::StandardButton res =
              RDDialog::question(this, tr("Unsupported version"),
                                 tr("Remote server on %1 has an incompatible version.\n"
                                    "Would you like to try to reinstall the version %2?")
                                     .arg(host.Name())
                                     .arg(lit(FULL_VERSION_STRING)),
                                 QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);

          if(res == QMessageBox::Yes)
          {
            LambdaThread *launchthread = new LambdaThread([&host]() {
              // since we have a protocol, try to force-launch which should attempt to reinstall.
              host.Launch();

              // update status
              host.CheckStatus();
            });
            launchthread->setName(lit("Remote host launch"));
            launchthread->start();

            ShowProgressDialog(this, tr("Attempting to update remote server, please wait..."),
                               [launchthread]() { return !launchthread->isRunning(); });

            launchthread->deleteLater();
          }
        });
      }

      if(!host.IsServerRunning() && !host.RunCommand().isEmpty())
      {
        GUIInvoke::call(this, [this]() {
          statusText->setText(tr("Running remote server command..."));
          statusProgress->setVisible(true);
          statusProgress->setMaximum(0);
        });

        ResultDetails launchResult = host.Launch();
        if(!launchResult.OK())
        {
          showLaunchError(launchResult);
        }

        // check if it's running now
        host.CheckStatus();

        GUIInvoke::call(this, [this]() { statusProgress->setVisible(false); });
      }

      ResultDetails result = {ResultCode::Succeeded};

      if(host.IsServerRunning() && !host.IsBusy())
      {
        result = m_Ctx.Replay().ConnectToRemoteServer(host);
      }

      GUIInvoke::call(this, [this, host, result]() {
        contextChooser->setIcon(host.IsServerRunning() && !host.IsBusy() ? Icons::connect()
                                                                         : Icons::disconnect());

        if(!result.OK())
        {
          contextChooser->setIcon(Icons::cross());
          contextChooser->setText(tr("Replay Context: %1").arg(tr("Local")));
          statusText->setText(tr("Connection failed: %1").arg(result.Message()));
        }
        else if(host.IsVersionMismatch())
        {
          statusText->setText(host.VersionMismatchError());
        }
        else if(host.IsBusy())
        {
          statusText->setText(tr("Remote server in use elsewhere"));
        }
        else if(host.IsServerRunning())
        {
          statusText->setText(tr("Remote server ready"));
        }
        else
        {
          if(!host.RunCommand().isEmpty())
            statusText->setText(tr("Remote server not running or failed to start"));
          else
            statusText->setText(tr("Remote server not running - no start command configured"));
        }

        contextChooser->setEnabled(true);

        if(m_Ctx.HasCaptureDialog())
          m_Ctx.GetCaptureDialog()->UpdateRemoteHost();
      });
    });
    th->setName(lit("Remote host check"));
    th->selfDelete(true);
    th->start();
  }
}

void MainWindow::switchContext()
{
  QAction *item = qobject_cast<QAction *>(QObject::sender());

  if(!item)
    return;

  bool ok = false;
  int hostIdx = item->data().toInt(&ok);

  if(ok)
    setRemoteHost(hostIdx);
}

void MainWindow::contextChooser_menuShowing()
{
  FillRemotesMenu(contextChooserMenu, true);
}

void MainWindow::statusDoubleClicked(QMouseEvent *event)
{
  showDebugMessageView();
}

void MainWindow::OnCaptureLoaded()
{
  ++m_MessageCheckGeneration;
  m_MessageCheckInFlight = false;

  // at first only allow the default save for temporary captures. It should be disabled if we have
  // loaded a 'permanent' capture from disk and haven't made any changes. It will be enabled as soon
  // as any changes are made.
  ui->action_Save_Capture_Inplace->setEnabled(m_Ctx.IsCaptureTemporary());
  ui->action_Save_Capture_As->setEnabled(true);
  ui->action_Close_Capture->setEnabled(true);
  ui->menu_Export_As->setEnabled(true);

  // don't allow changing context while capture is open
  contextChooser->setEnabled(false);

  statusProgress->setVisible(false);

  // don't allow capture recompress on opened images
  QString driver = m_Ctx.Replay().GetCaptureAccess()->DriverName();
  bool is_image = driver == lit("Image");
  ui->action_Recompress_Capture->setEnabled(!is_image);

  updateToolsMenuOptions();

  ui->action_Start_Replay_Loop->setEnabled(true);

  ui->action_Open_RGP_Profile->setEnabled(false);
  ui->action_Create_RGP_Profile->setEnabled(m_Ctx.APIProps().rgpCapture && m_Ctx.IsCaptureLocal());
  m_Ctx.Replay().AsyncInvoke([this](IReplayController *) {
    bool hasAMDGRPPorfile =
        (m_Ctx.Replay().GetCaptureAccess()->FindSectionByType(SectionType::AMDRGPProfile) >= 0);

    GUIInvoke::call(this, [this, hasAMDGRPPorfile]() {
      ui->action_Open_RGP_Profile->setEnabled(hasAMDGRPPorfile);
    });
  });

  setCaptureHasErrors(!m_Ctx.DebugMessages().empty());

  ui->action_Resolve_Symbols->setEnabled(false);

  m_Ctx.Replay().AsyncInvoke([this](IReplayController *) {
    bool hasResolver = m_Ctx.Replay().GetCaptureAccess()->HasCallstacks();

    GUIInvoke::call(this, [this, hasResolver]() {
      ui->action_Resolve_Symbols->setEnabled(hasResolver);
      ui->action_Resolve_Symbols->setText(hasResolver ? tr("Resolve Symbols")
                                                      : tr("Resolve Symbols - None in capture"));
    });
  });

  SetTitle();

  PopulateRecentCaptureFiles();

  if(m_Ctx.HasEventBrowser())
    ToolWindowManager::raiseToolWindow(m_Ctx.GetEventBrowser()->Widget());

  // the first time we load a capture with annotations, show/bring the annotation viewer to the
  // front. After that, if the user hides it we won't show it again.
  if(!m_Ctx.Config().Annotations_HasAutoShown && m_Ctx.FrameInfo().containsAnnotations)
  {
    m_Ctx.ShowAnnotationViewer();
    m_Ctx.Config().Annotations_HasAutoShown = true;
    ToolWindowManager::raiseToolWindow(m_Ctx.GetAnnotationViewer()->Widget());
  }
}

void MainWindow::OnCaptureClosed()
{
  ++m_MessageCheckGeneration;
  m_MessageCheckInFlight = false;

  ui->action_Save_Capture_Inplace->setEnabled(false);
  ui->action_Save_Capture_As->setEnabled(false);
  ui->action_Close_Capture->setEnabled(false);
  ui->menu_Export_As->setEnabled(false);

  ui->action_Start_Replay_Loop->setEnabled(false);
  ui->action_Open_RGP_Profile->setEnabled(false);
  ui->action_Create_RGP_Profile->setEnabled(false);

  contextChooser->setEnabled(true);

  statusText->setText(QString());
  statusIcon->setPixmap(QPixmap());
  statusProgress->setVisible(false);

  ui->action_Resolve_Symbols->setEnabled(false);
  ui->action_Resolve_Symbols->setText(tr("Resolve Symbols"));

  ui->action_Recompress_Capture->setEnabled(false);
  ui->action_EmbedExternalFiles->setEnabled(false);
  ui->action_RemoveExternalFiles->setEnabled(false);

  SetTitle(QString());

  // if the remote sever disconnected during capture replay, resort back to a 'disconnected' state
  if(m_Ctx.Replay().CurrentRemote().IsValid() && !m_Ctx.Replay().CurrentRemote().IsServerRunning())
  {
    statusText->setText(
        tr("Remote server disconnected. To attempt to reconnect please select it again."));
    contextChooser->setText(tr("Replay Context: %1").arg(tr("Local")));
    m_Ctx.Replay().DisconnectFromRemoteServer();

    if(m_Ctx.HasCaptureDialog())
      m_Ctx.GetCaptureDialog()->UpdateRemoteHost();
  }
}

void MainWindow::OnEventChanged(uint32_t eventId)
{
}

void MainWindow::RegisterShortcut(const rdcstr &shortcut, QWidget *widget, ShortcutCallback callback)
{
  QKeySequence ks = QKeySequence::fromString(shortcut);

  if(widget)
  {
    // we need to create a Qt shortcut for this widget. Even though we don't actually use the
    // callback, unless a shortcut exists Qt might not properly send the ShortcutOverride event to
    // our eventFilter - an example is on windows where Shift-F10 might go straight to a
    // ContextEvent. So we create a shortcut on this widget & key-sequence to force Qt to process it
    m_QtShortcuts.push_back(new QShortcut(ks, widget));

    m_WidgetShortcutCallbacks[ks][widget] = callback;
  }
  else
  {
    if(m_GlobalShortcutCallbacks[ks])
    {
      qCritical() << "Assigning duplicate global shortcut for" << ks;
      return;
    }

    m_GlobalShortcutCallbacks[ks] = callback;
  }
}

void MainWindow::UnregisterShortcut(const rdcstr &shortcut, QWidget *widget)
{
  if(widget)
  {
    // delete any Qt shortcuts we created for this widget
    for(auto it = m_QtShortcuts.begin(); it != m_QtShortcuts.end();)
    {
      if((*it)->parent() == widget)
      {
        delete *it;
        it = m_QtShortcuts.erase(it);
      }
      else
      {
        ++it;
      }
    }

    if(shortcut.isEmpty())
    {
      // if no shortcut is specified, remove all shortcuts for this widget
      for(QMap<QWidget *, ShortcutCallback> &sh : m_WidgetShortcutCallbacks)
        sh.remove(widget);
    }
    else
    {
      QKeySequence ks = QKeySequence::fromString(shortcut);

      m_WidgetShortcutCallbacks[ks].remove(widget);
    }
  }
  else
  {
    QKeySequence ks = QKeySequence::fromString(shortcut);

    m_GlobalShortcutCallbacks.remove(ks);
  }
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
  if(event->type() == QEvent::ShortcutOverride)
  {
    QKeyEvent *ke = (QKeyEvent *)event;

    QKeySequence pressed(ke->modifiers() | ke->key());

    // first see if there's a widget shortcut registered for this key. If so, check the focus
    // hierarchy to see if we have any matches
    QWidget *focus = QApplication::focusWidget();

    if(focus && m_WidgetShortcutCallbacks.contains(pressed))
    {
      const QMap<QWidget *, ShortcutCallback> callbacks = m_WidgetShortcutCallbacks[pressed];
      QList<QWidget *> widgets = callbacks.keys();

      while(focus)
      {
        // if we find a direct ancestor to the focus widget which is registered for this shortcut,
        // then use that callback
        if(widgets.contains(focus))
        {
          callbacks[focus](focus);
          event->accept();
          return true;
        }

        // keep searching up the hierarchy
        focus = focus->parentWidget();
      }
    }

    focus = QApplication::focusWidget();

    // if we didn't find matches or no such shortcut is registered, try global shortcuts
    if(m_GlobalShortcutCallbacks.contains(pressed))
    {
      m_GlobalShortcutCallbacks[pressed](focus);
      event->accept();
      return true;
    }
  }

  return QMainWindow::eventFilter(watched, event);
}

void MainWindow::on_action_Close_Capture_triggered()
{
  (void)PromptCloseCapture();
}

void MainWindow::on_action_Save_Capture_Inplace_triggered()
{
  bool saved = false;

  if(m_Ctx.IsCaptureTemporary() || !m_Ctx.IsCaptureLocal())
  {
    saved = PromptSaveCaptureAs();
  }
  else
  {
    if(m_Ctx.GetCaptureModifications() != CaptureModifications::NoModifications &&
       m_Ctx.IsCaptureLocal())
    {
      saved = m_Ctx.SaveCaptureTo(m_Ctx.GetCaptureFilename());
    }
  }

  if(saved)
    ui->action_Save_Capture_Inplace->setEnabled(false);
}

void MainWindow::on_action_Save_Capture_As_triggered()
{
  PromptSaveCaptureAs();
}

void MainWindow::on_action_About_triggered()
{
  AboutDialog about(this);
  RDDialog::show(&about);
}

void MainWindow::on_action_Mesh_Output_triggered()
{
  QWidget *meshPreview = m_Ctx.GetMeshPreview()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(meshPreview))
  {
    if(ui->toolWindowManager->areaOf(meshPreview))
      ToolWindowManager::raiseToolWindow(meshPreview);
    else
      ui->toolWindowManager->moveToolWindow(meshPreview, mainToolArea());
  }
  else
    ui->toolWindowManager->addToolWindow(meshPreview, mainToolArea());
}

void MainWindow::on_action_Bookmarks_triggered()
{
  CaptureContext &ctx = static_cast<CaptureContext &>(m_Ctx);
  QWidget *bookmarksView = ctx.GetBookmarksView();

  if(ui->toolWindowManager->toolWindows().contains(bookmarksView))
  {
    ToolWindowManager::raiseToolWindow(bookmarksView);
    return;
  }

  QWidget *reference = NULL;
  if(m_Ctx.HasAPIInspector() &&
     ui->toolWindowManager->toolWindows().contains(m_Ctx.GetAPIInspector()->Widget()))
    reference = m_Ctx.GetAPIInspector()->Widget();
  else if(m_Ctx.HasAnnotationViewer() &&
          ui->toolWindowManager->toolWindows().contains(m_Ctx.GetAnnotationViewer()->Widget()))
    reference = m_Ctx.GetAnnotationViewer()->Widget();

  if(reference)
  {
    ToolWindowManagerArea *area = ui->toolWindowManager->areaOf(reference);
    ui->toolWindowManager->addToolWindow(
        bookmarksView, ToolWindowManager::AreaReference(ToolWindowManager::AddTo, area));
    area = ui->toolWindowManager->areaOf(bookmarksView);
    area->tabBar()->moveTab(area->indexOf(bookmarksView), area->indexOf(reference));
  }
  else if(m_Ctx.HasEventBrowser() &&
          ui->toolWindowManager->toolWindows().contains(m_Ctx.GetEventBrowser()->Widget()))
  {
    ui->toolWindowManager->addToolWindow(
        bookmarksView,
        ToolWindowManager::AreaReference(
            ToolWindowManager::BottomOf,
            ui->toolWindowManager->areaOf(m_Ctx.GetEventBrowser()->Widget())));
  }
  else
  {
    ui->toolWindowManager->addToolWindow(bookmarksView, leftToolArea());
  }

  ToolWindowManager::raiseToolWindow(bookmarksView);
}

void MainWindow::on_action_API_Inspector_triggered()
{
  CaptureContext &ctx = static_cast<CaptureContext &>(m_Ctx);
  QWidget *apiInspector = m_Ctx.GetAPIInspector()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(apiInspector))
  {
    ToolWindowManager::raiseToolWindow(apiInspector);
  }
  else
  {
    if(ctx.HasBookmarksView() &&
       ui->toolWindowManager->toolWindows().contains(ctx.GetBookmarksView()))
    {
      ToolWindowManager::AreaReference ref(
          ToolWindowManager::AddTo, ui->toolWindowManager->areaOf(ctx.GetBookmarksView()));
      ui->toolWindowManager->addToolWindow(apiInspector, ref);
    }
    else if(m_Ctx.HasEventBrowser() &&
       ui->toolWindowManager->toolWindows().contains(m_Ctx.GetEventBrowser()->Widget()))
    {
      ToolWindowManager::AreaReference ref(
          ToolWindowManager::BottomOf,
          ui->toolWindowManager->areaOf(m_Ctx.GetEventBrowser()->Widget()));
      ui->toolWindowManager->addToolWindow(apiInspector, ref);
    }
    else
    {
      ui->toolWindowManager->addToolWindow(apiInspector, leftToolArea());
    }
  }
}

void MainWindow::on_action_Annotation_Viewer_triggered()
{
  CaptureContext &ctx = static_cast<CaptureContext &>(m_Ctx);
  QWidget *annotViewer = m_Ctx.GetAnnotationViewer()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(annotViewer))
  {
    ToolWindowManager::raiseToolWindow(annotViewer);
  }
  else
  {
    if(m_Ctx.HasAPIInspector() &&
       ui->toolWindowManager->toolWindows().contains(m_Ctx.GetAPIInspector()->Widget()))
    {
      ToolWindowManager::AreaReference ref(
          ToolWindowManager::AddTo, ui->toolWindowManager->areaOf(m_Ctx.GetAPIInspector()->Widget()));
      ui->toolWindowManager->addToolWindow(annotViewer, ref);
    }
    else if(ctx.HasBookmarksView() &&
            ui->toolWindowManager->toolWindows().contains(ctx.GetBookmarksView()))
    {
      ToolWindowManager::AreaReference ref(
          ToolWindowManager::AddTo, ui->toolWindowManager->areaOf(ctx.GetBookmarksView()));
      ui->toolWindowManager->addToolWindow(annotViewer, ref);
    }
    else if(m_Ctx.HasEventBrowser() &&
            ui->toolWindowManager->toolWindows().contains(m_Ctx.GetEventBrowser()->Widget()))
    {
      ToolWindowManager::AreaReference ref(
          ToolWindowManager::BottomOf,
          ui->toolWindowManager->areaOf(m_Ctx.GetEventBrowser()->Widget()));
      ui->toolWindowManager->addToolWindow(annotViewer, ref);
    }
    else
    {
      ui->toolWindowManager->addToolWindow(annotViewer, leftToolArea());
    }
  }
}

void MainWindow::on_action_Event_Browser_triggered()
{
  QWidget *eventBrowser = m_Ctx.GetEventBrowser()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(eventBrowser))
    ToolWindowManager::raiseToolWindow(eventBrowser);
  else
    ui->toolWindowManager->addToolWindow(eventBrowser, leftToolArea());
}

void MainWindow::on_action_Texture_Viewer_triggered()
{
  QWidget *textureViewer = m_Ctx.GetTextureViewer()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(textureViewer))
    ToolWindowManager::raiseToolWindow(textureViewer);
  else
    ui->toolWindowManager->addToolWindow(textureViewer, mainToolArea());
}

void MainWindow::on_action_Pipeline_State_triggered()
{
  QWidget *pipelineViewer = m_Ctx.GetPipelineViewer()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(pipelineViewer))
    ToolWindowManager::raiseToolWindow(pipelineViewer);
  else
    ui->toolWindowManager->addToolWindow(pipelineViewer, mainToolArea());
}

void MainWindow::on_action_Launch_Application_triggered()
{
  ICaptureDialog *capDialog = m_Ctx.GetCaptureDialog();

  capDialog->SetInjectMode(false);

  if(ui->toolWindowManager->toolWindows().contains(capDialog->Widget()))
    ToolWindowManager::raiseToolWindow(capDialog->Widget());
  else
    ui->toolWindowManager->addToolWindow(capDialog->Widget(), mainToolArea());
}

void MainWindow::on_action_Inject_into_Process_triggered()
{
  ICaptureDialog *capDialog = m_Ctx.GetCaptureDialog();

  capDialog->SetInjectMode(true);

  if(ui->toolWindowManager->toolWindows().contains(capDialog->Widget()))
    ToolWindowManager::raiseToolWindow(capDialog->Widget());
  else
    ui->toolWindowManager->addToolWindow(capDialog->Widget(), mainToolArea());
}

void MainWindow::on_action_Errors_and_Warnings_triggered()
{
  QWidget *debugMessages = m_Ctx.GetDebugMessageView()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(debugMessages))
    ToolWindowManager::raiseToolWindow(debugMessages);
  else
    ui->toolWindowManager->addToolWindow(debugMessages, mainToolArea());
}

void MainWindow::on_action_Comments_triggered()
{
  QWidget *comments = m_Ctx.GetCommentView()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(comments))
    ToolWindowManager::raiseToolWindow(comments);
  else
    ui->toolWindowManager->addToolWindow(comments, mainToolArea());
}

void MainWindow::on_action_Statistics_Viewer_triggered()
{
  QWidget *stats = m_Ctx.GetStatisticsViewer()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(stats))
    ToolWindowManager::raiseToolWindow(stats);
  else
    ui->toolWindowManager->addToolWindow(stats, mainToolArea());
}

void MainWindow::on_action_Timeline_triggered()
{
  QWidget *stats = m_Ctx.GetTimelineBar()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(stats))
    ToolWindowManager::raiseToolWindow(stats);
  else
    ui->toolWindowManager->addToolWindow(
        stats,
        ToolWindowManager::AreaReference(ToolWindowManager::TopWindowSide, mainToolArea().area()));
}

void MainWindow::on_action_Python_Shell_triggered()
{
  QWidget *py = m_Ctx.GetPythonShell()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(py))
    ToolWindowManager::raiseToolWindow(py);
  else
    ui->toolWindowManager->addToolWindow(py, mainToolArea());
}

void MainWindow::on_action_API_Monitor_triggered()
{
  CaptureContext &ctx = static_cast<CaptureContext &>(m_Ctx);
  ApiMonitorWindow *monWin = ctx.GetApiMonitorWindow();
  QWidget *mon = monWin->Widget();

  if(ui->toolWindowManager->toolWindows().contains(mon))
    ToolWindowManager::raiseToolWindow(mon);
  else
    ui->toolWindowManager->addToolWindow(mon, mainToolArea());

  // Auto-connect to the most recent LiveCapture if one exists and window is disconnected
  if(!m_LiveCaptures.isEmpty())
    monWin->SetTargetConnection(m_LiveCaptures.last());
}

void MainWindow::on_action_AI_Assistant_triggered()
{
  showAIAssistant();
}

void MainWindow::showAIAssistant()
{
  CaptureContext &ctx = static_cast<CaptureContext &>(m_Ctx);
  AIAssistant *assistantWindow = ctx.GetAIAssistant();
  QWidget *assistant = assistantWindow->Widget();

  if(ui->toolWindowManager->toolWindows().contains(assistant))
  {
    ui->toolWindowManager->setToolWindowProperties(assistant, ToolWindowManager::HideOnClose);
    if(ui->toolWindowManager->areaOf(assistant) == NULL)
      ui->toolWindowManager->moveToolWindow(assistant, mainToolArea());
    ToolWindowManager::raiseToolWindow(assistant);
  }
  else
  {
    ui->toolWindowManager->addToolWindow(assistant, mainToolArea(), ToolWindowManager::HideOnClose);
  }
}

void MainWindow::on_action_Resolve_Symbols_triggered()
{
  ANALYTIC_SET(UIFeatures.CallstackResolve, true);

  if(!m_Ctx.Replay().GetCaptureAccess())
  {
    RDDialog::critical(
        this, tr("Not Available"),
        tr("Callstack resolution is not available.\n\nCheck remote server connection."));
    return;
  }

  float progress = 0.0f;
  bool finished = false;

  m_Ctx.Replay().AsyncInvoke([this, &progress, &finished](IReplayController *) {
    ResultDetails success = m_Ctx.Replay().GetCaptureAccess()->InitResolver(
        true, [&progress](float p) { progress = p; });

    if(!success.OK())
    {
      RDDialog::critical(
          this, tr("Error loading symbols"),
          tr("Couldn't load symbols for callstack resolution.\n\n%1").arg(success.Message()));
    }

    finished = true;
  });

  ShowProgressDialog(
      this, tr("Resolving symbols, please wait..."), [&finished]() { return finished; },
      [&progress]() { return progress; });

  if(m_Ctx.HasAPIInspector())
    m_Ctx.GetAPIInspector()->Refresh();
}

void MainWindow::on_action_Recompress_Capture_triggered()
{
  m_Ctx.RecompressCapture();
}

void MainWindow::on_action_EmbedExternalFiles_triggered()
{
  m_Ctx.EmbedDependentFiles();
}

void MainWindow::on_action_RemoveExternalFiles_triggered()
{
  m_Ctx.RemoveDependentFiles();
}

void MainWindow::on_action_Start_Replay_Loop_triggered()
{
  if(!m_Ctx.IsCaptureLoaded())
    return;

  RDDialog popup;
  popup.setWindowFlags(popup.windowFlags() & ~Qt::WindowContextHelpButtonHint);
  popup.setWindowIcon(windowIcon());

  const TextureDescription *displayTex = NULL;

  const ActionDescription *lastAction = m_Ctx.GetLastAction();

  displayTex = m_Ctx.GetTexture(lastAction->copyDestination);
  if(!displayTex)
    displayTex = m_Ctx.GetTexture(lastAction->outputs[0]);

  if(!displayTex)
  {
    // if no texture was bound, then use the first colour swapbuffer
    for(const TextureDescription &tex : m_Ctx.GetTextures())
    {
      if((tex.creationFlags & TextureCategory::SwapBuffer) &&
         tex.format.compType != CompType::Depth && tex.format.type != ResourceFormatType::D16S8 &&
         tex.format.type != ResourceFormatType::D24S8 && tex.format.type != ResourceFormatType::D32S8)
      {
        displayTex = &tex;
        break;
      }
    }
  }

  if(!displayTex)
  {
    // if still no texture was found, then use the biggest colour render target
    for(const TextureDescription &tex : m_Ctx.GetTextures())
    {
      if((tex.creationFlags & TextureCategory::ColorTarget) &&
         tex.format.compType != CompType::Depth && tex.format.type != ResourceFormatType::D16S8 &&
         tex.format.type != ResourceFormatType::D24S8 && tex.format.type != ResourceFormatType::D32S8)
      {
        if(displayTex == NULL || tex.width * tex.height > displayTex->width * displayTex->height)
          displayTex = &tex;
      }
    }
  }

  ResourceId id;

  if(displayTex)
  {
    id = displayTex->resourceId;
    popup.resize((int)displayTex->width, (int)displayTex->height);
    popup.setWindowTitle(tr("Looping replay of %1 Displaying %2")
                             .arg(m_Ctx.GetCaptureFilename())
                             .arg(m_Ctx.GetResourceName(id)));
  }
  else
  {
    popup.resize(100, 100);
    popup.setWindowTitle(
        tr("Looping replay of %1 Displaying %2").arg(m_Ctx.GetCaptureFilename()).arg(tr("nothing")));
  }

  WindowingData winData = m_Ctx.CreateWindowingData(&popup);

  m_Ctx.Replay().AsyncInvoke([winData, id](IReplayController *r) { r->ReplayLoop(winData, id); });

  QObject::connect(&popup, &RDDialog::aboutToClose,
                   [this](QCloseEvent *) { m_Ctx.Replay().CancelReplayLoop(); });
  QObject::connect(&popup, &RDDialog::keyPress, [this](QKeyEvent *e) {
    if(e->matches(QKeySequence::Cancel))
      m_Ctx.Replay().CancelReplayLoop();
  });

  RDDialog::show(&popup);

  m_Ctx.Replay().CancelReplayLoop();
}

void MainWindow::on_action_Open_RGP_Profile_triggered()
{
  if(!m_Ctx.IsCaptureLoaded())
    return;

  int idx = m_Ctx.Replay().GetCaptureAccess()->FindSectionByType(SectionType::AMDRGPProfile);

  if(idx < 0)
    return;

  QString path = QDir::temp().absoluteFilePath(lit("renderdoc_extracted.rgp"));

  QFile f(path);
  if(f.open(QIODevice::WriteOnly | QIODevice::Truncate))
  {
    bytebuf buf = m_Ctx.Replay().GetCaptureAccess()->GetSectionContents(idx);

    f.write((const char *)buf.data(), (qint64)buf.size());
    f.flush();
  }
  else
  {
    qCritical() << "Couldn't open temporary file " << path << " for write";
    return;
  }

  m_Ctx.OpenRGPProfile(path);
}

void MainWindow::on_action_Create_RGP_Profile_triggered()
{
  if(!m_Ctx.IsCaptureLoaded())
    return;

  if(m_Ctx.Replay().GetCaptureAccess()->FindSectionByType(SectionType::AMDRGPProfile) >= 0)
  {
    QMessageBox::StandardButton res = RDDialog::question(
        this, tr("Existing RGP profile"), tr("Capture already contains an RGP profile. Overwrite?"),
        QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);

    if(res != QMessageBox::Yes)
      return;
  }

  QDialog popup;
  popup.setWindowFlags(popup.windowFlags() & ~Qt::WindowContextHelpButtonHint);
  popup.setWindowIcon(windowIcon());
  popup.resize(128, 16);
  popup.setWindowTitle(tr("Making RGP Profile from %1").arg(m_Ctx.GetCaptureFilename()));

  WindowingData winData = m_Ctx.CreateWindowingData(&popup);

  rdcstr path;

  m_Ctx.Replay().AsyncInvoke([this, winData, &popup, &path](IReplayController *r) {
    path = r->CreateRGPProfile(winData);
    GUIInvoke::call(this, [&popup]() { popup.close(); });
  });

  RDDialog::show(&popup);

  qInfo() << "RGP Capture created at" << QString(path);
  m_Ctx.OpenRGPProfile(path);

  if(!path.isEmpty())
  {
    QFile f(path);
    if(f.open(QIODevice::ReadOnly))
    {
      QByteArray contents = f.readAll();

      bytebuf buf;
      buf.resize(contents.count());
      memcpy(&buf[0], contents.data(), contents.count());

      SectionProperties props;
      props.type = SectionType::AMDRGPProfile;
      props.version = 1;
      props.flags = SectionFlags::ZstdCompressed;

      m_Ctx.Replay().GetCaptureAccess()->WriteSection(props, buf);

      ui->action_Open_RGP_Profile->setEnabled(true);
    }
    else
    {
      qCritical() << "Couldn't read from temporary RGP capture at " << QString(path);
    }
  }
}

void MainWindow::on_action_Attach_to_Running_Instance_triggered()
{
  on_action_Manage_Remote_Servers_triggered();
}

void MainWindow::on_action_Manage_Extensions_triggered()
{
  ExtensionManager manager(m_Ctx);
  RDDialog::show(&manager);
}

void MainWindow::on_action_Manage_Remote_Servers_triggered()
{
  LambdaThread *th = new LambdaThread([this]() {
    m_Ctx.Config().UpdateEnumeratedProtocolDevices();

    GUIInvoke::call(this, [this]() {
      RemoteManager *rm = new RemoteManager(m_Ctx, this);
      RDDialog::show(rm);
      // now that we're done with it, the manager deletes itself when all lookups terminate (or
      // immediately if there are no lookups ongoing).
      rm->closeWhenFinished();
    });
  });
  th->start();
  th->wait(500);
  if(th->isRunning())
  {
    ShowProgressDialog(this, tr("Updating available devices, please wait..."),
                       [th]() { return !th->isRunning(); });
  }
  th->deleteLater();
}

void MainWindow::on_action_Settings_triggered()
{
  SettingsDialog about(m_Ctx, this);
  RDDialog::show(&about);
}

void MainWindow::on_action_View_Documentation_triggered()
{
  QFileInfo fi(QGuiApplication::applicationFilePath());

  if(fi.absoluteDir().exists(lit("renderdoc.chm")))
    QDesktopServices::openUrl(
        QUrl::fromLocalFile(fi.absoluteDir().absoluteFilePath(lit("renderdoc.chm"))));
  else
    QDesktopServices::openUrl(QUrl::fromUserInput(lit("https://renderdoc.org/docs")));
}

void MainWindow::on_action_Source_on_GitHub_triggered()
{
  QDesktopServices::openUrl(BreadRelease::RepositoryPage());
}

void MainWindow::on_action_Build_Release_Downloads_triggered()
{
  QDesktopServices::openUrl(BreadRelease::ReleasesPage());
}

void MainWindow::on_action_Show_Tips_triggered()
{
  TipsDialog tipsDialog(m_Ctx, this);
  RDDialog::show(&tipsDialog);
}

void MainWindow::on_action_Counter_Viewer_triggered()
{
  QWidget *performanceCounterViewer = m_Ctx.GetPerformanceCounterViewer()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(performanceCounterViewer))
    ToolWindowManager::raiseToolWindow(performanceCounterViewer);
  else
    ui->toolWindowManager->addToolWindow(performanceCounterViewer, mainToolArea());
}

void MainWindow::on_action_Resource_Inspector_triggered()
{
  QWidget *resourceInspector = m_Ctx.GetResourceInspector()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(resourceInspector))
    ToolWindowManager::raiseToolWindow(resourceInspector);
  else
    ui->toolWindowManager->addToolWindow(resourceInspector, mainToolArea());
}

void MainWindow::on_action_Send_Error_Report_triggered()
{
  sendErrorReport(false);
}

void MainWindow::sendErrorReport(bool forceCaptureInclusion)
{
  if(!ErrorReportsAllowed())
    return;

  rdcstr report;
  RENDERDOC_CreateBugReport(RENDERDOC_GetLogFile(), "", report);

  QVariantMap json;

  json[lit("version")] = lit(FULL_VERSION_STRING);
  json[lit("gitcommit")] = QString::fromLatin1(RENDERDOC_GetCommitHash());
  json[lit("replaycrash")] = 1;
  json[lit("manual")] = 1;
  json[lit("forcecapture")] = forceCaptureInclusion ? 1 : 0;
  json[lit("report")] = (QString)report;

  CrashDialog crash(m_Ctx.Config(), json, this);

  RDDialog::show(&crash);

  m_Ctx.Config().Save();
  PopulateReportedBugs();

  QFile::remove(QString(report));
}

void MainWindow::on_action_Check_for_Updates_triggered()
{
  CheckUpdates(true);
}

void MainWindow::showDiagnosticLogView()
{
  QWidget *logView = m_Ctx.GetDiagnosticLogView()->Widget();

  if(ui->toolWindowManager->toolWindows().contains(logView))
    ToolWindowManager::raiseToolWindow(logView);
  else
    ui->toolWindowManager->addToolWindow(logView, mainToolArea());
}

void MainWindow::updateAvailable_triggered()
{
  bool mismatch = HandleMismatchedVersions();
  if(mismatch)
    return;

  if(m_Ctx.Config().CheckUpdate_AllowChecks && m_Ctx.Config().CheckUpdate_UpdateAvailable)
    UpdatePopup(BreadRelease::InstalledVersion(),
                QString(m_Ctx.Config().CheckUpdate_UpdateResponse).toUtf8());
}

void MainWindow::saveLayout_triggered()
{
  LoadSaveLayout(qobject_cast<QAction *>(QObject::sender()), true);
}

void MainWindow::loadLayout_triggered()
{
  LoadSaveLayout(qobject_cast<QAction *>(QObject::sender()), false);
}

void MainWindow::updateToolsMenuOptions()
{
  if(m_Ctx.Replay().GetCaptureAccess())
  {
    m_Ctx.Replay().AsyncInvoke([this](IReplayController *) {
      bool hasEmbeddedDependencies = m_Ctx.Replay().GetCaptureAccess()->HasEmbeddedDependencies();
      bool hasPendingDependencies = m_Ctx.Replay().GetCaptureAccess()->HasPendingDependencies();

      GUIInvoke::call(this, [this, hasEmbeddedDependencies, hasPendingDependencies]() {
        ui->action_EmbedExternalFiles->setEnabled(!hasEmbeddedDependencies && hasPendingDependencies);
        ui->action_RemoveExternalFiles->setEnabled(hasEmbeddedDependencies);
      });
    });
  }
}

void MainWindow::closeEvent(QCloseEvent *event)
{
  if(m_BreadCaptureWatchTimer)
    m_BreadCaptureWatchTimer->stop();
  m_BreadWatcher.active = false;
  if(m_BreadGlobalHookOwned && RENDERDOC_IsGlobalHookActive())
  {
    RENDERDOC_StopGlobalHook();
    m_BreadGlobalHookOwned = false;
  }

  if(RENDERDOC_IsGlobalHookActive())
  {
    RDDialog::critical(this, tr("Global hook active"),
                       tr("Cannot close RdcBread while global hook is active."));
    event->ignore();
    return;
  }

  if(!PromptCloseCapture())
  {
    event->ignore();
    return;
  }

  bool noToAll = false;

  QList<QPointer<LiveCapture>> liveCaptures;

  int unsavedCaps = 0;
  for(QPointer<LiveCapture> live : m_LiveCaptures)
  {
    unsavedCaps += live->unsavedCaptureCount();
    liveCaptures.append(live);
  }

  for(QPointer<LiveCapture> live : liveCaptures)
  {
    // The live capture could be deleted during this loop via the save capture modal message box
    // message pump of an earlier live capture
    if(live.isNull())
      continue;

    // if the user previously selected 'no to all' in the save prompts below, apply that to all
    // subsequent live captures by skipping the check and unconditionally cleaning all captures
    if(!noToAll)
    {
      if(!live->checkAllowClose(unsavedCaps, noToAll))
      {
        event->ignore();
        return;
      }
    }

    live->cleanItems();
    delete live;
  }

  if(m_Ctx.HasPythonShell())
  {
    IPythonShell *shell = m_Ctx.GetPythonShell();

    if(!shell->CheckUnsavedChanges())
    {
      event->ignore();
      return;
    }
  }

  SaveLayout(0);
}

void MainWindow::changeEvent(QEvent *event)
{
  if(event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
    QPixmapCache::clear();
}

QString MainWindow::dragFilename(const QMimeData *mimeData)
{
  if(mimeData->hasUrls())
  {
    QList<QUrl> urls = mimeData->urls();
    if(urls.size() == 1 && urls[0].isLocalFile())
    {
      QFileInfo f(urls[0].toLocalFile());
      if(f.exists())
        return f.absoluteFilePath();
    }
  }

  return QString();
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
  if(!dragFilename(event->mimeData()).isEmpty())
    event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *event)
{
  QString fn = dragFilename(event->mimeData());
  if(!fn.isEmpty())
  {
    // we defer this so we can return immediately and unblock whichever application dropped the
    // item.
    GUIInvoke::defer(this, [this, fn]() { LoadFromFilename(fn, false); });
  }
}

void MainWindow::LoadSaveLayout(QAction *action, bool save)
{
  if(action == NULL)
  {
    qWarning() << "NULL action passed to LoadSaveLayout - bad signal?";
    return;
  }

  bool success = false;

  if(action == ui->action_Save_Default_Layout)
  {
    success = SaveLayout(0);
  }
  else if(action == ui->action_Load_Default_Layout)
  {
    success = LoadLayout(0);
  }
  else
  {
    QString name = action->objectName();
    name.remove(0, name.size() - 1);
    int idx = name.toInt();

    if(idx > 0)
    {
      if(save)
        success = SaveLayout(idx);
      else
        success = LoadLayout(idx);
    }
  }

  if(!success)
  {
    if(save)
      RDDialog::critical(this, tr("Error saving layout"), tr("Couldn't save layout"));
    else
      RDDialog::critical(this, tr("Error loading layout"), tr("Couldn't load layout"));
  }
}

QVariantMap MainWindow::saveState()
{
  QVariantMap state = ui->toolWindowManager->saveState();

  state[lit("mainWindowGeometry")] = QString::fromLatin1(saveGeometry().toBase64());
  // i18n-ignore: internal layout migration key, never shown to the user.
  state[lit("bookmarksViewLayoutVersion")] = 1;

  return state;
}

bool MainWindow::restoreState(QVariantMap &state)
{
  // i18n-ignore: persisted ToolWindowManager version key.
  const bool supported = state.value(lit("toolWindowManagerStateFormat")).toInt() == 1;
  // i18n-ignore: persisted ToolWindowManager root key.
  const bool hasMainWrapper = !state.value(lit("mainWrapper")).toMap().isEmpty();
  if(!supported || !hasMainWrapper)
    return false;

  restoreGeometry(QByteArray::fromBase64(state[lit("mainWindowGeometry")].toByteArray()));

  ui->toolWindowManager->restoreState(state);

  CaptureContext &ctx = static_cast<CaptureContext &>(m_Ctx);
  if(ctx.HasAIAssistant())
    ui->toolWindowManager->setToolWindowProperties(ctx.GetAIAssistant()->Widget(),
                                                   ToolWindowManager::HideOnClose);

  return true;
}

bool MainWindow::SaveLayout(int layout)
{
  qInfo() << "SaveLayout " << layout;
  QString path = GetLayoutPath(layout);

  QVariantMap state = saveState();

  QSaveFile f(path);
  if(f.open(QIODevice::WriteOnly | QIODevice::Text) && SaveToJSON(state, f, JSON_ID, JSON_VER) &&
     f.commit())
    return true;

  qWarning() << "Couldn't write to " << path << " " << f.errorString();

  return false;
}

bool MainWindow::LoadLayout(int layout)
{
  qInfo() << "LoadLayout " << layout;
  QString path = GetLayoutPath(layout);

  QFile f(path);
  if(f.open(QIODevice::ReadOnly | QIODevice::Text))
  {
    QVariantMap state;

    bool success = LoadFromJSON(state, f, JSON_ID, JSON_VER);

    if(!success)
      return false;

    if(restoreState(state))
    {
      // Close any windows which have now become orphaned
      foreach(QWidget *toolWindow, ui->toolWindowManager->toolWindows())
      {
        if(ui->toolWindowManager->areaOf(toolWindow) == NULL)
        {
          // An omitted frame-flow tab is an intentional choice in this saved layout. Keep its
          // in-memory analysis alive but hidden instead of inserting it into a custom layout.
          // i18n-ignore: stable first-party dock identity stored in layout files.
          if(toolWindow->objectName() == lit("breadFrameRenderFlow"))
            continue;
          // First-party Python panels own unsaved documents and asynchronous callbacks.
          // Loading an older layout must not destroy them behind their controllers' backs.
          // i18n-ignore: first-party widget lifecycle property, never user-visible.
          // Bread AI may have an active conversation even when an older layout omits its tab.
          // HideOnClose is deliberately bypassed by forceCloseToolWindow, so preserve it here too.
          if(toolWindow->property("breadPreserveOnLayoutRestore").toBool() ||
             dynamic_cast<AIAssistant *>(toolWindow))
          {
            ui->toolWindowManager->moveToolWindow(toolWindow, mainToolArea());
            continue;
          }
          qInfo() << "Manually closing orphaned window " << toolWindow->objectName();
          ui->toolWindowManager->forceCloseToolWindow(toolWindow);
        }
      }

      // Add Bookmarks once when upgrading an existing default layout. The feature version is
      // persisted so a user who later closes the window keeps that choice on the next launch.
      // i18n-ignore: internal layout migration key, never shown to the user.
      if(layout == 0 && state[lit("bookmarksViewLayoutVersion")].toInt() < 1)
        on_action_Bookmarks_triggered();

      ClampLayoutGeometry();

      // Notify the already-running Python integration after the complete native restore. At
      // startup it will instead find and adopt the placeholder when it registers its windows.
      // i18n-ignore: internal UI-only layout lifecycle notification, not a user-facing value.
      setProperty("breadFrameFlowLayoutGeneration",
                  property("breadFrameFlowLayoutGeneration").toInt() + 1);
      return true;
    }
    return false;
  }

  qInfo() << "Couldn't load layout from " << path << " " << f.errorString();

  return false;
}

void MainWindow::showLaunchError(ResultDetails result)
{
  QString message;
  switch(result.code)
  {
    case ResultCode::AndroidGrantPermissionsFailed:
      message =
          tr("%1.\n\n"
             "Please manually allow the RdcBread program storage permissions on your device "
             "to ensure correct functionality.")
              .arg(result.Message());
      break;
    case ResultCode::AndroidABINotFound:
      message = tr("%1.\n\nPlease check device connection and result.").arg(result.Message());
      break;
    case ResultCode::AndroidAPKFolderNotFound: message = result.Message(); break;
    case ResultCode::AndroidAPKInstallFailed:
      message = tr("%1.\n\nPlease check that your device is connected and accessible to "
                   "adb, and that installing APKs over USB is allowed.")
                    .arg(result.Message());
      break;
    case ResultCode::AndroidAPKVerifyFailed:
      message =
          tr("Couldn't correctly verify installed APK version.\n\n"
             "Please check your installation is not corrupted."
#if !RENDERDOC_OFFICIAL_BUILD
             " Or if this is a custom build check that all ABIs are built at the same version as "
             "this program."
#endif
          );
      break;
    default:
      message = tr("Error encountered launching RdcBread remote server: %1.").arg(result.Message());
      break;
  }
  GUIInvoke::call(this, [this, message]() {
    RDDialog::warning(this, tr("Problems launching RdcBread remote server"), message);
  });
}

bool MainWindow::isUnshareableDeviceInUse()
{
  if(!m_Ctx.Replay().CurrentRemote().Protocol())
    return false;

  rdcstr host = m_Ctx.Replay().CurrentRemote().Hostname();

  if(m_Ctx.Replay().CurrentRemote().Protocol()->SupportsMultiplePrograms(host))
    return false;

  uint32_t ident = RENDERDOC_EnumerateRemoteTargets(host, 0);
  return ident != 0;
}
