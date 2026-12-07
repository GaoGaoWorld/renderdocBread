/******************************************************************************
 * The MIT License (MIT)
 *
 * Copyright (c) 2016-2026 Baldur Karlsson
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

#include "CaptureDialog.h"
#include <QDesktopServices>
#include <QDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>
#include "Code/QRDUtils.h"
#include "Code/qprocessinfo.h"
#include "Windows/Dialogs/EnvironmentEditor.h"
#include "Windows/Dialogs/LiveCapture.h"
#include "Windows/Dialogs/VirtualFileDialog.h"
#include "Windows/MainWindow.h"
#include "flowlayout/FlowLayout.h"
#include "toolwindowmanager/ToolWindowManager.h"
#include "ui_CaptureDialog.h"

#define JSON_ID "rdocCaptureSettings"
#define JSON_VER 1

static QString GetDescription(const EnvironmentModification &env)
{
  QString ret;

  if(env.mod == EnvMod::Append)
    ret = QCoreApplication::translate("CaptureDialog", "Append %1 with %2 using %3")
              .arg(env.name)
              .arg(env.value)
              .arg(ToQDisplayStr(env.sep));
  else if(env.mod == EnvMod::Prepend)
    ret = QCoreApplication::translate("CaptureDialog", "Prepend %1 with %2 using %3")
              .arg(env.name)
              .arg(env.value)
              .arg(ToQDisplayStr(env.sep));
  else
    ret = QCoreApplication::translate("CaptureDialog", "Set %1 to %2")
              .arg(env.name)
              .arg(env.value);

  return ret;
}

Q_DECLARE_METATYPE(CaptureSettings);

void CaptureDialog::initWarning(RDLabel *warning)
{
  if(!warning)
    return;

  if(warning->devicePixelRatio() >= 2)
    warning->setText(warning->text().replace(lit(".png"), lit("@2x.png")));

  auto calcPaletteFromStyle = [warning](QEvent *) {
    QPalette pal = warning->palette();

    QColor base = pal.color(QPalette::ToolTipBase);

    pal.setColor(QPalette::Foreground, pal.color(QPalette::ToolTipText));
    pal.setColor(QPalette::Window, base);
    pal.setColor(QPalette::Base, base.darker(120));

    warning->setPalette(pal);
  };

  calcPaletteFromStyle(NULL);

  warning->setBackgroundRole(QPalette::Window);
  warning->setForegroundRole(QPalette::Foreground);

  QObject::connect(warning, &RDLabel::mouseMoved,
                   [warning](QMouseEvent *) { warning->setBackgroundRole(QPalette::Base); });
  QObject::connect(warning, &RDLabel::leave,
                   [warning]() { warning->setBackgroundRole(QPalette::Window); });
  QObject::connect(warning, &RDLabel::styleChanged, calcPaletteFromStyle);

  warning->setAutoFillBackground(true);
  warning->setMouseTracking(true);
  warning->setVisible(false);
}

QString CaptureDialog::mostRecentFilename()
{
  return ConfigFilePath(lit("most_recent.cap"));
}

void CaptureDialog::PopulateMostRecent()
{
  QString filename = mostRecentFilename();

  if(QFile::exists(filename))
  {
    CaptureSettings settings = LoadSettingsFromDisk(filename);

    if(!settings.executable.isEmpty())
    {
      ui->loadLastCapture->setEnabled(true);

      QString exe = settings.executable;

      // if the executable isn't a path, display the full name
      bool fullName = (exe.indexOf(QLatin1Char('/')) < 0 && exe.indexOf(QLatin1Char('\\')) < 0);

      // if it's not a windows path and only contains one '/', it's an android package so also
      // display the full name
      fullName |= (exe.indexOf(QLatin1Char('\\')) < 0 && exe.count(QLatin1Char('/')) == 1);

      if(fullName)
      {
        ui->loadLastCapture->setText(tr("Load Last Settings - %1").arg(exe));
      }
      else
      {
        int offs = exe.lastIndexOf(QLatin1Char('\\'));
        if(offs > 0)
          exe.remove(0, offs + 1);
        offs = exe.lastIndexOf(QLatin1Char('/'));
        if(offs > 0)
          exe.remove(0, offs + 1);
        ui->loadLastCapture->setText(tr("Load Last Settings - %1").arg(exe));
      }
      return;
    }
  }

  ui->loadLastCapture->setEnabled(false);
  ui->loadLastCapture->setText(tr("Load Last Settings"));
}

CaptureDialog::CaptureDialog(ICaptureContext &ctx, OnCaptureMethod captureCallback,
                             OnInjectMethod injectCallback, MainWindow *main, QWidget *parent)
    : QFrame(parent), ui(new Ui::CaptureDialog), m_Ctx(ctx), m_Main(main)
{
  ui->setupUi(this);

  ui->exePath->setFont(Formatter::PreferredFont());
  ui->workDirPath->setFont(Formatter::PreferredFont());
  ui->cmdline->setFont(Formatter::PreferredFont());
  ui->processList->setFont(Formatter::PreferredFont());

  // setup FlowLayout for options group
  {
    QLayout *oldLayout = ui->optionsGroup->layout();

    QObjectList options = ui->optionsGroup->children();
    options.removeOne((QObject *)oldLayout);

    delete oldLayout;

    FlowLayout *optionsFlow = new FlowLayout(ui->optionsGroup, -1, 3, 3);

    optionsFlow->setFixedGrid(true);

    for(QObject *o : options)
      optionsFlow->addWidget(qobject_cast<QWidget *>(o));

    ui->optionsGroup->setLayout(optionsFlow);
  }

  ui->envVar->setEnabled(false);

  m_ProcessModel = new QStandardItemModel(0, 3, this);

  m_ProcessModel->setHeaderData(0, Qt::Horizontal, tr("Name"));
  m_ProcessModel->setHeaderData(1, Qt::Horizontal, tr("PID"));
  m_ProcessModel->setHeaderData(2, Qt::Horizontal, tr("Window Title"));

  QSortFilterProxyModel *proxy = new QSortFilterProxyModel(this);

  proxy->setSourceModel(m_ProcessModel);
  // filter on all columns
  proxy->setFilterKeyColumn(-1);
  // allow updating the underlying model
  proxy->setDynamicSortFilter(true);
  // use case-insensitive filtering
  proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);

  ui->processList->setModel(proxy);
  ui->processList->setAlternatingRowColors(true);

  // sort by PID by default
  ui->processList->sortByColumn(1, Qt::AscendingOrder);

  // Set up warning for host layer config
  initWarning(ui->vulkanLayerWarn);
  ui->vulkanLayerWarn->setVisible(RENDERDOC_NeedVulkanLayerRegistration(NULL));
  QObject::connect(ui->vulkanLayerWarn, &RDLabel::clicked, this,
                   &CaptureDialog::vulkanLayerWarn_mouseClick);

  // Set up scanning for Android apps
  initWarning(ui->androidScan);

  // Set up warning for Android apps
  initWarning(ui->androidWarn);
  QObject::connect(ui->androidWarn, &RDLabel::clicked, this, &CaptureDialog::androidWarn_mouseClick);

  QObject::connect(ui->exePath, &RDLineEdit::keyPress, this, &CaptureDialog::lineEdit_keyPress);
  QObject::connect(ui->workDirPath, &RDLineEdit::keyPress, this, &CaptureDialog::lineEdit_keyPress);
  QObject::connect(ui->cmdline, &RDLineEdit::keyPress, this, &CaptureDialog::lineEdit_keyPress);

  m_AndroidFlags = AndroidFlags::NoFlags;

  m_CaptureCallback = captureCallback;
  m_InjectCallback = injectCallback;

  SetSettings(CaptureSettings());

  UpdateOptionalSettingsVisibility();

  UpdateGlobalHook();

  PopulateMostRecent();
}

CaptureDialog::~CaptureDialog()
{
  m_Ctx.BuiltinWindowClosed(this);

  if(ui->toggleGlobal->isChecked())
  {
    ui->toggleGlobal->setChecked(false);

    UpdateGlobalHook();
  }

  delete ui;
}

void CaptureDialog::SetInjectMode(bool inject)
{
  m_Inject = inject;

  if(inject)
  {
    ui->injectGroup->setVisible(true);
    ui->exeGroup->setVisible(false);
    ui->topVerticalSpacer->spacerItem()->changeSize(0, 0, QSizePolicy::Minimum, QSizePolicy::Minimum);
    ui->verticalLayout->invalidate();

    ui->globalGroup->setVisible(false);

    fillProcessList();

    ui->launch->setText(tr("Inject"));
    this->setWindowTitle(tr("Inject into Process"));
  }
  else
  {
    ui->injectGroup->setVisible(false);
    ui->exeGroup->setVisible(true);
    ui->topVerticalSpacer->spacerItem()->changeSize(0, 0, QSizePolicy::Minimum,
                                                    QSizePolicy::Expanding);
    ui->verticalLayout->invalidate();

    ui->globalGroup->setVisible(m_Ctx.Config().AllowGlobalHook);

    ui->launch->setText(tr("Launch"));
    this->setWindowTitle(tr("Launch Application"));
  }
}

void CaptureDialog::on_CaptureCallstacks_toggled(bool checked)
{
  if(ui->CaptureCallstacks->isChecked())
  {
    ui->CaptureCallstacksOnlyActions->setEnabled(true);
  }
  else
  {
    ui->CaptureCallstacksOnlyActions->setChecked(false);
    ui->CaptureCallstacksOnlyActions->setEnabled(false);
  }
}

void CaptureDialog::on_processFilter_textChanged(const QString &filter)
{
  QSortFilterProxyModel *model = (QSortFilterProxyModel *)ui->processList->model();

  if(model == NULL)
    return;

  model->setFilterFixedString(filter);
}

void CaptureDialog::on_exePath_textChanged(const QString &text)
{
  QString exe = text;

  // This is likely due to someone pasting a full path copied using copy path. Removing the quotes
  // is safe in any case
  if(exe.startsWith(QLatin1Char('"')) && exe.endsWith(QLatin1Char('"')) && exe.count() > 2)
  {
    exe = exe.mid(1, exe.count() - 2);
    ui->exePath->setText(exe);
    return;
  }

  QFileInfo f(exe);
  QDir dir = f.dir();
  bool valid = dir.makeAbsolute();

  if(valid && f.isAbsolute())
  {
    QString path = dir.absolutePath();

    if(!m_Ctx.Replay().CurrentRemote().IsValid())
      path = QDir::toNativeSeparators(path);

    // match the path separators from the path
    if(exe.count(QLatin1Char('/')) > exe.count(QLatin1Char('\\')))
      path = path.replace(QLatin1Char('\\'), QLatin1Char('/'));
    else
      path = path.replace(QLatin1Char('/'), QLatin1Char('\\'));

    ui->workDirPath->setPlaceholderText(path);
  }
  else if(exe.isEmpty())
  {
    ui->workDirPath->setPlaceholderText(QString());
  }

  UpdateGlobalHook();
}

void CaptureDialog::vulkanLayerWarn_mouseClick()
{
  QString caption = tr("Configure Vulkan layer settings in registry?");

  VulkanLayerRegistrationInfo info;

  RENDERDOC_NeedVulkanLayerRegistration(&info);

  const bool hasOtherJSON = bool(info.flags & VulkanLayerFlags::OtherInstallsRegistered);
  const bool thisRegistered = bool(info.flags & VulkanLayerFlags::ThisInstallRegistered);
  const bool needElevation = bool(info.flags & VulkanLayerFlags::NeedElevation);
  const bool userRegisterable = bool(info.flags & VulkanLayerFlags::UserRegisterable);
  const bool registerAll = bool(info.flags & VulkanLayerFlags::RegisterAll);
  const bool updateAllowed = bool(info.flags & VulkanLayerFlags::UpdateAllowed);

  if(info.flags & VulkanLayerFlags::Unfixable)
  {
    QString msg =
        tr("There is an unfixable problem with your vulkan layer configuration.\n\n"
           "This is most commonly caused by having a distribution-provided package of RenderDoc "
           "installed, which cannot be modified by another build of RenderDoc.\n\n"
           "Please consult the RenderDoc documentation, or package/distribution documentation on "
           "linux. ");

    if(info.otherJSONs.size() > 1)
      msg += tr("Conflicting manifests:\n\n");
    else
      msg += tr("Conflicting manifest:\n\n");

    for(const rdcstr &j : info.otherJSONs)
      msg += j + lit("\n");

    RDDialog::critical(this, tr("Unfixable vulkan layer configuration"), msg);
    return;
  }

  QString msg =
      tr("Vulkan capture happens through the API's layer mechanism. RenderDoc has detected that ");

  if(hasOtherJSON)
  {
    if(info.otherJSONs.size() > 1)
      msg +=
          tr("there are other conflicting RenderDoc builds registered already. They must be "
             "disabled so that vulkan programs can be captured without crashes.");
    else
      msg +=
          tr("there is another conflicting RenderDoc build registered already. It must be disabled "
             "so that vulkan programs can be captured without crashes.");

    if(!thisRegistered)
      msg += tr(" Also ");
  }

  if(!thisRegistered)
  {
    msg +=
        tr("the layer for this installation is not yet registered. This could be due to an "
           "upgrade from a version that didn't support Vulkan, or if this version is just a loose "
           "unzip/dev build.");
  }

  msg += tr("\n\nWould you like to proceed with the following changes?\n\n");

  if(hasOtherJSON)
  {
    for(const rdcstr &j : info.otherJSONs)
      msg += (updateAllowed ? tr("Unregister/update: %1\n") : tr("Unregister: %1\n")).arg(j);

    msg += lit("\n");
  }

  if(!thisRegistered)
  {
    if(registerAll)
    {
      for(const rdcstr &j : info.myJSONs)
        msg += (updateAllowed ? tr("Register/update: %1\n") : tr("Register: %1\n")).arg(j);
    }
    else
    {
      msg += updateAllowed ? tr("Register one of:\n") : tr("Register/update one of:\n");
      for(const rdcstr &j : info.myJSONs)
        msg += tr("  -- %1\n").arg(j);
    }

    msg += lit("\n");
  }

  if(needElevation)
    msg +=
        tr("Due to some builds being in privileged locations, RenderDoc must elevate permissions "
           "to update them.\n\n");

  msg += tr("This is a one-off change, it won't be needed again unless the installation moves.");

  QMessageBox::StandardButton install = RDDialog::question(this, caption, msg, RDDialog::YesNoCancel);

  if(install == QMessageBox::Yes)
  {
    bool admin = needElevation;
    bool system = true;    // default to system-wide install
    bool run = true;       // default to running

    // if we could install user-local, ask the user if that's what they want.
    if(userRegisterable)
    {
      msg =
          tr("Do you want to install the layer at a system level?\n\n"
             "If you click 'No', the layer will be installed at a per-user level.");

      if(needElevation)
        msg +=
            tr("\n\nNote that RenderDoc needs to elevate permissions to update the registration "
               "regardless.");
      else
        msg +=
            tr("\n\nNote that RenderDoc will need to elevate permissions to register at system "
               "level.");

      QMessageBox::StandardButton elevate =
          RDDialog::question(this, tr("Install at system level"), msg, RDDialog::YesNoCancel);

      if(elevate == QMessageBox::Yes)
        admin = system = true;
      else if(elevate == QMessageBox::No)
        system = false;

      run = (elevate != QMessageBox::Cancel);
    }

    if(run)
    {
      auto regComplete = [this, admin]() {
        bool needReg = RENDERDOC_NeedVulkanLayerRegistration(NULL);
        ui->vulkanLayerWarn->setVisible(needReg);

#if !defined(Q_OS_LINUX) || defined(Q_OS_FREEBSD)
        // can't alert the user on linux because the command might still be running - there's
        // seemingly no portable way to wait for the command to finish.
        if(needReg)
        {
          QString err = tr("Vulkan layer registration failed for unknown reasons.");

          if(admin)
            err += tr(" Ensure that the elevation to admin permissions succeeded.");

          RDDialog::critical(this, tr("Layer registration failed"), err);
        }
#endif
      };

      if(admin)
      {
// linux sometimes can't run GUI apps as root, so we have to run renderdoccmd. Check that it's
// installed, error if not, then invoke it.
#if defined(Q_OS_LINUX) || defined(Q_OS_FREEBSD)
        QDir binDir = QFileInfo(qApp->applicationFilePath()).absoluteDir();

        QString cmd = lit("renderdoccmd");

        if(binDir.exists(cmd))
        {
          // it's next to our exe, run that
          cmd = binDir.absoluteFilePath(cmd);
        }
        else
        {
          QString inPath = QStandardPaths::findExecutable(cmd);

          if(inPath.isEmpty())
          {
            RDDialog::critical(
                this, tr("Can't locate renderdoccmd"),
                tr("On linux we must run renderdoccmd as root to register the layer, because "
                   "graphical applications like qrenderdoc may fail to launch.\n\n"
                   "renderdoccmd could not be located either next to this qrenderdoc executable or "
                   "in PATH."));
            return;
          }

          // it's in the path, we can continue
        }

        QStringList renderdoccmdParams;

        renderdoccmdParams << lit("vulkanlayer");
        renderdoccmdParams << lit("--register");
        if(system)
          renderdoccmdParams << lit("--system");
        else
          renderdoccmdParams << lit("--user");

        if(!RunProcessAsAdmin(cmd, renderdoccmdParams, this, true, regComplete))
          regComplete();
#else
        QStringList qrenderdocParams;

        qrenderdocParams << lit("--install_vulkan_layer");
        if(system)
          qrenderdocParams << lit("root");

        if(!RunProcessAsAdmin(qApp->applicationFilePath(), qrenderdocParams, this, false, regComplete))
          regComplete();
#endif
        return;
      }
      else
      {
        QProcess *process = new QProcess;
        process->start(qApp->applicationFilePath(), QStringList()
                                                        << lit("--install_vulkan_layer")
                                                        << (system ? lit("root") : lit("user")));
        process->waitForFinished(300);

        // when the process exits, delete
        QObject::connect(process, OverloadedSlot<int, QProcess::ExitStatus>::of(&QProcess::finished),
                         [regComplete, process](int exitCode, QProcess::ExitStatus) {
                           process->deleteLater();
                           regComplete();
                         });
      }
    }

    ui->vulkanLayerWarn->setVisible(RENDERDOC_NeedVulkanLayerRegistration(NULL));
  }
}

void CaptureDialog::CheckAndroidSetup(QString &filename)
{
  ui->androidScan->setVisible(true);
  ui->androidWarn->setVisible(false);

  LambdaThread *scan = new LambdaThread([this, filename]() {
    rdcstr host = m_Ctx.Replay().CurrentRemote().Hostname();
    RENDERDOC_CheckAndroidPackage(host, filename, &m_AndroidFlags);

    const bool debuggable = bool(m_AndroidFlags & AndroidFlags::Debuggable);
    const bool hasroot = bool(m_AndroidFlags & AndroidFlags::RootAccess);

    if(!debuggable && !hasroot)
    {
      // Check failed - set the warning visible
      GUIInvoke::call(this, [this]() {
        ui->androidScan->setVisible(false);
        ui->androidWarn->setVisible(true);
      });
    }
    else
    {
      // Check passed, either app is debuggable or we have root - no warnings needed
      GUIInvoke::call(this, [this]() {
        ui->androidScan->setVisible(false);
        ui->androidWarn->setVisible(false);
      });
    }
  });

  scan->setName(lit("CheckAndroidSetup"));
  scan->selfDelete(true);
  scan->start();
}

void CaptureDialog::androidWarn_mouseClick()
{
  QString exe = ui->exePath->text();

  RemoteHost remote = m_Ctx.Replay().CurrentRemote();

  if(!remote.IsValid())
  {
    RDDialog::critical(this, tr("Android server disconnected"),
                       tr("You've been disconnected from the android server.\n\n"
                          "Please reconnect before attempting to fix package problems."));
    return;
  }

  rdcstr host = remote.Hostname();

  QString caption = tr("Application is not debuggable");

  QString msg = tr(R"(In order to debug on Android, the package must be <b>debuggable</b>.
<br><br>
On UE4 you must disable <em>for distribution</em>, on Unity enable <em>development mode</em>.
)");

  RDDialog::information(this, caption, msg);
}

void CaptureDialog::lineEdit_keyPress(QKeyEvent *ev)
{
  if((ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter) &&
     ev->modifiers() & Qt::ControlModifier)
  {
    Launch();
  }
}

void CaptureDialog::on_processRefesh_clicked()
{
  fillProcessList();
}

bool CaptureDialog::checkAllowClose()
{
  if(RENDERDOC_IsGlobalHookActive())
  {
    RDDialog::critical(this, tr("Global hook active"),
                       tr("Cannot close this window while global hook is active."));
    return false;
  }

  return true;
}

void CaptureDialog::on_exePathBrowse_clicked()
{
  QString initDir;
  QString initExe;

  QFileInfo f(ui->exePath->text());
  QDir dir = f.dir();
  if(f.isAbsolute() && dir.exists())
  {
    initDir = dir.absolutePath();
    initExe = f.fileName();
  }
  else if(m_Ctx.Replay().CurrentRemote().IsValid())
  {
    initDir = m_Ctx.Replay().CurrentRemote().LastCapturePath();
  }
  else if(!m_Ctx.Config().LastCapturePath.isEmpty())
  {
    initDir = m_Ctx.Config().LastCapturePath;
    if(!m_Ctx.Config().LastCaptureExe.isEmpty())
      initExe = m_Ctx.Config().LastCaptureExe;
  }

  QString filename;
  bool remoteSelection = false;

  if(m_Ctx.Replay().CurrentRemote().IsValid())
  {
    VirtualFileDialog vfd(m_Ctx, initDir, this);
    RDDialog::show(&vfd);
    filename = vfd.chosenPath();
    remoteSelection = true;
  }
  else
  {
    filename = RDDialog::getExecutableFileName(this, tr("Choose executable"), initDir, initExe);
  }

  if(!filename.isEmpty())
  {
    SetExecutableFilename(filename, remoteSelection);

    if(m_Ctx.Replay().CurrentRemote().Protocol() &&
       m_Ctx.Replay().CurrentRemote().Protocol()->GetProtocolName() == "adb")
    {
      CheckAndroidSetup(filename);
    }
  }
}

void CaptureDialog::on_workDirBrowse_clicked()
{
  QString initDir = ui->workDirPath->text();

  if(initDir.isEmpty())
  {
    if(m_Ctx.Replay().CurrentRemote().IsValid())
    {
      initDir = m_Ctx.Replay().CurrentRemote().LastCapturePath();
    }
    else if(!QDir(initDir).exists())
    {
      QDir dir = QFileInfo(ui->exePath->text()).dir();
      if(dir.exists())
        initDir = dir.absolutePath();
      else if(!m_Ctx.Config().LastCapturePath.isEmpty())
        initDir = m_Ctx.Config().LastCapturePath;
      else
        initDir = QString();
    }
  }

  QString dir;

  if(m_Ctx.Replay().CurrentRemote().IsValid())
  {
    VirtualFileDialog vfd(m_Ctx, initDir, this);
    vfd.setDirBrowse();
    RDDialog::show(&vfd);
    dir = vfd.chosenPath();
  }
  else
  {
    dir = RDDialog::getExistingDirectory(this, tr("Choose working directory"), initDir);
  }

  if(!dir.isEmpty())
    ui->workDirPath->setText(dir);
}

void CaptureDialog::on_envVarEdit_clicked()
{
  EnvironmentEditor envEditor(this);

  for(const EnvironmentModification &mod : m_EnvModifications)
    envEditor.addModification(mod, true);

  int res = RDDialog::show(&envEditor);

  if(res)
    SetEnvironmentModifications(envEditor.modifications());
}

void CaptureDialog::on_monitorScriptBrowse_clicked()
{
  QString initDir;
  if(!ui->monitorScriptPath->text().isEmpty())
    initDir = QFileInfo(ui->monitorScriptPath->text()).absolutePath();
  else if(!ui->exePath->text().isEmpty())
    initDir = QFileInfo(ui->exePath->text()).absolutePath();

  QString filename = RDDialog::getOpenFileName(this, tr("Open Monitor Script"), initDir,
                                               tr("Python Scripts (*.py);;All Files (*)"));

  if(!filename.isEmpty())
    ui->monitorScriptPath->setText(filename);
}

void CaptureDialog::on_customDllBrowse_clicked()
{
  QString initDir;
  if(!ui->customDllPath->text().isEmpty())
    initDir = QFileInfo(ui->customDllPath->text()).absolutePath();
  else
    initDir = QCoreApplication::applicationDirPath();    // same dir as qrenderdoc.exe / system_load.dll

  QString filename = RDDialog::getOpenFileName(this, tr("Choose Custom Inject DLL"), initDir,
                                               tr("DLL Files (*.dll);;All Files (*)"));

  if(!filename.isEmpty())
    ui->customDllPath->setText(filename);
}

void CaptureDialog::on_toggleGlobal_clicked()
{
  if(!ui->toggleGlobal->isEnabled())
    return;

  ui->toggleGlobal->setEnabled(false);

  QList<QWidget *> enableDisableWidgets = {ui->exePath,       ui->exePathBrowse, ui->workDirPath,
                                           ui->workDirBrowse, ui->cmdline,       ui->launch,
                                           ui->saveSettings,  ui->loadSettings};

  for(QWidget *o : ui->optionsGroup->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly))
    if(o)
      enableDisableWidgets << o;

  for(QWidget *o : ui->actionGroup->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly))
    if(o)
      enableDisableWidgets << o;

  if(ui->toggleGlobal->isChecked())
  {
    if(!IsRunningAsAdmin())
    {
      QMessageBox::StandardButton res = RDDialog::question(
          this, tr("Restart as admin?"),
          tr("BreadUltra needs to restart with administrator privileges. Restart?"),
          RDDialog::YesNoCancel);

      if(res == QMessageBox::Yes)
      {
        QString capfile = QDir::temp().absoluteFilePath(lit("global.cap"));

        bool wasChecked = ui->AutoStart->isChecked();
        ui->AutoStart->setChecked(false);

        SaveSettings(capfile);

        ui->AutoStart->setChecked(wasChecked);

        // save the config here explicitly
        m_Ctx.Config().Save();

        bool success = RunProcessAsAdmin(qApp->applicationFilePath(), QStringList() << capfile);

        if(success)
        {
          // close the config so that when we're shutting down we don't conflict with new process
          // loading
          m_Ctx.Config().Close();
          m_Ctx.GetMainWindow()->Widget()->close();
          return;
        }

        // don't restart if it failed for some reason (e.g. user clicked no to the elevation prompt)
        ui->toggleGlobal->setChecked(false);
        ui->toggleGlobal->setEnabled(true);
        return;
      }
      else
      {
        ui->toggleGlobal->setChecked(false);
        ui->toggleGlobal->setEnabled(true);
        return;
      }
    }

    setEnabledMultiple(enableDisableWidgets, false);

    ui->toggleGlobal->setText(tr("Disable Global Hook"));

    if(RENDERDOC_IsGlobalHookActive())
      RENDERDOC_StopGlobalHook();

    QString exe = ui->exePath->text();

    QString capturefile = m_Ctx.TempCaptureFilename(QFileInfo(exe).baseName());

    // Write monitor script to temp file for the target DLL to pick up
    WritePendingMonitorScript();

    // Set or clear the custom inject DLL path before enabling the global hook.
    ApplyCustomInjectDLLSetting();

    ResultDetails success = RENDERDOC_StartGlobalHook(exe, capturefile, Settings().options);

    if(!success.OK())
    {
      // tidy up and exit
      RDDialog::critical(this, tr("Couldn't start global hook"),
                         tr("Aborting. Couldn't start global hook.\n"
                            "%1")
                             .arg(success.Message()));

      setEnabledMultiple(enableDisableWidgets, true);

      // won't recurse because it's not enabled yet
      ui->toggleGlobal->setChecked(false);
      ui->toggleGlobal->setText(tr("Enable Global Hook"));
      ui->toggleGlobal->setEnabled(true);
      return;
    }
  }
  else
  {
    // not checked
    if(RENDERDOC_IsGlobalHookActive())
      RENDERDOC_StopGlobalHook();

    setEnabledMultiple(enableDisableWidgets, true);

    ui->toggleGlobal->setText(tr("Enable Global Hook"));
  }

  ui->toggleGlobal->setEnabled(true);

  UpdateGlobalHook();
}

void CaptureDialog::on_saveSettings_clicked()
{
  QString filename = RDDialog::getSaveFileName(this, tr("Save Settings As"), QString(),
                                               tr("Capture settings (*.cap)"));

  if(!filename.isEmpty())
  {
    QDir dirinfo = QFileInfo(filename).dir();
    if(dirinfo.exists())
    {
      SaveSettings(filename);
      AddRecentFile(m_Ctx.Config().RecentCaptureSettings, filename);
      m_Main->PopulateRecentCaptureSettings();
    }
  }
}

void CaptureDialog::on_loadSettings_clicked()
{
  QString filename = RDDialog::getOpenFileName(this, tr("Open Settings"), QString(),
                                               tr("Capture settings (*.cap)"));

  if(!filename.isEmpty() && QFileInfo::exists(filename))
  {
    LoadSettings(filename);
    AddRecentFile(m_Ctx.Config().RecentCaptureSettings, filename);
  }
}

void CaptureDialog::on_loadLastCapture_clicked()
{
  LoadSettings(mostRecentFilename());
}

static QString LiveCaptureProfilesFilePath()
{
  QString overridePath =
      QString::fromUtf8(qgetenv("REPLAYLAB_LIVE_CAPTURE_PROFILES_PATH")).trimmed();
  if(!overridePath.isEmpty())
    return overridePath;

  QString appData = QString::fromUtf8(qgetenv("APPDATA")).trimmed();
  if(!appData.isEmpty())
    return QDir(appData).filePath(QStringLiteral("ReplayLab/live_capture_profiles.json"));

  QString configDir = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
  return QDir(configDir).filePath(QStringLiteral("ReplayLab/live_capture_profiles.json"));
}

static QJsonObject LoadLiveCaptureProfilesStore(const QString &filePath)
{
  QFile file(filePath);
  if(!file.exists() || !file.open(QIODevice::ReadOnly | QIODevice::Text))
    return QJsonObject();

  QJsonParseError err;
  QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
  if(err.error != QJsonParseError::NoError || !doc.isObject())
    return QJsonObject();

  return doc.object();
}

static bool SaveLiveCaptureProfilesStore(const QString &filePath, const QJsonObject &store)
{
  QFileInfo info(filePath);
  QDir().mkpath(info.absolutePath());
  QSaveFile out(filePath);
  if(!out.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
    return false;

  QJsonDocument doc(store);
  out.write(doc.toJson(QJsonDocument::Indented));
  return out.commit();
}

void CaptureDialog::on_savedProfiles_clicked()
{
  const QString configPath = LiveCaptureProfilesFilePath();

  QDialog dlg(this);
  dlg.setWindowTitle(tr("Saved Injection Profiles"));
  dlg.resize(840, 500);

  QVBoxLayout *root = new QVBoxLayout(&dlg);

  QLabel *pathLabel =
      new QLabel(tr("Configuration file: %1").arg(QDir::toNativeSeparators(configPath)), &dlg);
  pathLabel->setWordWrap(true);
  pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  root->addWidget(pathLabel);

  QTableWidget *table = new QTableWidget(0, 5, &dlg);
  table->setHorizontalHeaderLabels(QStringList() << tr("Executable") << tr("Preferred Method")
                                                 << tr("APIs") << tr("Admin") << tr("Updated"));
  table->setSelectionBehavior(QAbstractItemView::SelectRows);
  table->setSelectionMode(QAbstractItemView::SingleSelection);
  table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table->setAlternatingRowColors(true);
  table->horizontalHeader()->setStretchLastSection(true);
  table->verticalHeader()->setVisible(false);
  root->addWidget(table, 3);

  QPlainTextEdit *details = new QPlainTextEdit(&dlg);
  details->setReadOnly(true);
  details->setMaximumHeight(150);
  details->setPlaceholderText(tr("Select a saved game profile to inspect its strategy details."));
  root->addWidget(details, 1);

  QHBoxLayout *btnRow = new QHBoxLayout();
  QPushButton *loadBtn = new QPushButton(tr("Load into Launch Form"), &dlg);
  QPushButton *deleteBtn = new QPushButton(tr("Delete Selected"), &dlg);
  QPushButton *openFolderBtn = new QPushButton(tr("Open Config Folder"), &dlg);
  QPushButton *refreshBtn = new QPushButton(tr("Refresh"), &dlg);
  QPushButton *closeBtn = new QPushButton(tr("Close"), &dlg);
  loadBtn->setEnabled(false);
  deleteBtn->setEnabled(false);
  btnRow->addWidget(loadBtn);
  btnRow->addWidget(deleteBtn);
  btnRow->addWidget(openFolderBtn);
  btnRow->addWidget(refreshBtn);
  btnRow->addStretch(1);
  btnRow->addWidget(closeBtn);
  root->addLayout(btnRow);

  QJsonObject store;
  QStringList rowKeys;

  auto populateTable = [&]() {
    store = LoadLiveCaptureProfilesStore(configPath);
    QJsonObject profiles = store.value(QStringLiteral("profiles")).toObject();
    rowKeys = profiles.keys();
    std::sort(rowKeys.begin(), rowKeys.end(), [&](const QString &a, const QString &b) {
      QString ua = profiles.value(a).toObject().value(QStringLiteral("updated_at")).toString();
      QString ub = profiles.value(b).toObject().value(QStringLiteral("updated_at")).toString();
      return ua > ub;
    });

    table->setRowCount(rowKeys.size());
    for(int i = 0; i < rowKeys.size(); ++i)
    {
      QJsonObject entry = profiles.value(rowKeys[i]).toObject();
      QString exeName = entry.value(QStringLiteral("exe_name")).toString();
      QString exePath = entry.value(QStringLiteral("exe_path")).toString();
      if(exeName.isEmpty())
        exeName = QFileInfo(exePath).fileName();

      QJsonObject pref = entry.value(QStringLiteral("preferred_strategy")).toObject();
      QString methodSummary = tr("(none verified)");
      if(!pref.isEmpty())
      {
        QString action = pref.value(QStringLiteral("action")).toString();
        QString method = pref.value(QStringLiteral("inject_method")).toString();
        QString hookMode = pref.value(QStringLiteral("hook_mode")).toString();
        QStringList parts;
        if(!action.isEmpty())
          parts << action;
        if(!method.isEmpty() && method != QStringLiteral("auto"))
          parts << method;
        if(!hookMode.isEmpty())
          parts << hookMode;
        methodSummary = parts.isEmpty() ? QStringLiteral("auto") : parts.join(QStringLiteral(" / "));
      }

      QStringList apis;
      for(const QJsonValue &v : entry.value(QStringLiteral("detected_apis")).toArray())
        apis << v.toString();

      QString adminText = entry.value(QStringLiteral("requires_admin")).toBool() ? tr("Yes") : tr("No");
      QString updated = entry.value(QStringLiteral("updated_at")).toString();

      table->setItem(i, 0, new QTableWidgetItem(exeName));
      table->setItem(i, 1, new QTableWidgetItem(methodSummary));
      table->setItem(i, 2, new QTableWidgetItem(apis.join(QStringLiteral(", "))));
      table->setItem(i, 3, new QTableWidgetItem(adminText));
      table->setItem(i, 4, new QTableWidgetItem(updated));
    }

    table->resizeColumnsToContents();
    details->clear();
    loadBtn->setEnabled(false);
    deleteBtn->setEnabled(false);

    if(rowKeys.isEmpty())
      details->setPlainText(
          tr("No saved game injection profiles found yet. Once Bread AI completes a live capture "
             "injection, verified strategies are automatically stored here for priority reuse."));
  };

  auto updateDetails = [&]() {
    int row = table->currentRow();
    bool valid = (row >= 0 && row < rowKeys.size());
    loadBtn->setEnabled(valid);
    deleteBtn->setEnabled(valid);
    if(!valid)
    {
      details->clear();
      return;
    }

    QJsonObject entry = store.value(QStringLiteral("profiles")).toObject().value(rowKeys[row]).toObject();
    QJsonObject pref = entry.value(QStringLiteral("preferred_strategy")).toObject();
    QStringList lines;
    lines << tr("Executable: %1").arg(entry.value(QStringLiteral("exe_path")).toString());
    if(!pref.isEmpty())
    {
      QString launcher = pref.value(QStringLiteral("launcher_path")).toString();
      if(!launcher.isEmpty())
        lines << tr("Launcher: %1").arg(launcher);
      QString workDir = pref.value(QStringLiteral("working_dir")).toString();
      if(!workDir.isEmpty())
        lines << tr("Working Directory: %1").arg(workDir);
      QString cmdLine = pref.value(QStringLiteral("cmd_line")).toString();
      if(!cmdLine.isEmpty())
        lines << tr("Command-line Arguments: %1").arg(cmdLine);
      lines << tr("Inject Method: %1 | Action: %2")
                   .arg(pref.value(QStringLiteral("inject_method")).toString())
                   .arg(pref.value(QStringLiteral("action")).toString());
      QString notes = pref.value(QStringLiteral("notes")).toString();
      if(!notes.isEmpty())
        lines << tr("Notes: %1").arg(notes);
    }
    int workingCount = entry.value(QStringLiteral("working_strategies")).toArray().size();
    int failedCount = entry.value(QStringLiteral("failed_strategies")).toArray().size();
    lines << tr("Recorded strategies: %1 working, %2 failed").arg(workingCount).arg(failedCount);
    details->setPlainText(lines.join(QLatin1Char('\n')));
  };

  QObject::connect(table, &QTableWidget::itemSelectionChanged, updateDetails);
  QObject::connect(refreshBtn, &QPushButton::clicked, populateTable);
  QObject::connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

  QObject::connect(openFolderBtn, &QPushButton::clicked, [&]() {
    QFileInfo info(configPath);
    QDir().mkpath(info.absolutePath());
    QDesktopServices::openUrl(QUrl::fromLocalFile(info.absolutePath()));
  });

  QObject::connect(deleteBtn, &QPushButton::clicked, [&]() {
    int row = table->currentRow();
    if(row < 0 || row >= rowKeys.size())
      return;
    QString key = rowKeys[row];
    QJsonObject profiles = store.value(QStringLiteral("profiles")).toObject();
    profiles.remove(key);
    store.insert(QStringLiteral("profiles"), profiles);
    if(!SaveLiveCaptureProfilesStore(configPath, store))
    {
      RDDialog::critical(&dlg, tr("Error saving profiles"),
                         tr("Could not update %1.").arg(QDir::toNativeSeparators(configPath)));
      return;
    }
    populateTable();
  });

  auto applySelectedProfile = [&]() {
    int row = table->currentRow();
    if(row < 0 || row >= rowKeys.size())
      return;
    QJsonObject entry = store.value(QStringLiteral("profiles")).toObject().value(rowKeys[row]).toObject();
    QJsonObject pref = entry.value(QStringLiteral("preferred_strategy")).toObject();

    CaptureSettings settings = Settings();
    settings.inject = false;
    QString targetExe = entry.value(QStringLiteral("exe_path")).toString();
    QString launcher = pref.value(QStringLiteral("launcher_path")).toString();
    settings.executable = !launcher.isEmpty() ? launcher : targetExe;
    settings.workingDir = pref.value(QStringLiteral("working_dir")).toString();
    if(settings.workingDir.isEmpty() && !settings.executable.isEmpty())
      settings.workingDir = QFileInfo(settings.executable).absolutePath();
    settings.commandLine =
        !launcher.isEmpty() ? pref.value(QStringLiteral("launcher_args")).toString()
                            : pref.value(QStringLiteral("cmd_line")).toString();

    QJsonObject opts = pref.value(QStringLiteral("capture_options")).toObject();
    if(opts.contains(QStringLiteral("hook_into_children")))
      settings.options.hookIntoChildren = opts.value(QStringLiteral("hook_into_children")).toBool();
    if(opts.contains(QStringLiteral("allow_fullscreen")))
      settings.options.allowFullscreen = opts.value(QStringLiteral("allow_fullscreen")).toBool();
    if(opts.contains(QStringLiteral("allow_vsync")))
      settings.options.allowVSync = opts.value(QStringLiteral("allow_vsync")).toBool();
    if(opts.contains(QStringLiteral("api_validation")))
      settings.options.apiValidation = opts.value(QStringLiteral("api_validation")).toBool();
    if(opts.contains(QStringLiteral("capture_callstacks")))
      settings.options.captureCallstacks = opts.value(QStringLiteral("capture_callstacks")).toBool();
    if(opts.contains(QStringLiteral("ref_all_resources")))
      settings.options.refAllResources = opts.value(QStringLiteral("ref_all_resources")).toBool();
    if(opts.contains(QStringLiteral("capture_all_cmd_lists")))
      settings.options.captureAllCmdLists = opts.value(QStringLiteral("capture_all_cmd_lists")).toBool();
    if(opts.contains(QStringLiteral("verify_buffer_access")))
      settings.options.verifyBufferAccess = opts.value(QStringLiteral("verify_buffer_access")).toBool();
    if(opts.contains(QStringLiteral("delay_for_debugger")))
      settings.options.delayForDebugger = (uint32_t)opts.value(QStringLiteral("delay_for_debugger")).toInt();
    if(opts.contains(QStringLiteral("soft_memory_limit")))
      settings.options.softMemoryLimit = (uint32_t)opts.value(QStringLiteral("soft_memory_limit")).toInt();

    QString injectMethod = pref.value(QStringLiteral("inject_method")).toString().trimmed();
    if(!injectMethod.isEmpty())
    {
      SDObject *setting = RENDERDOC_SetConfigSetting("Inject_Method");
      if(setting)
        setting->data.str = injectMethod.toUtf8().data();
    }

    settings.autoStart = false;
    SetSettings(settings);
    dlg.accept();
  };

  QObject::connect(loadBtn, &QPushButton::clicked, applySelectedProfile);
  QObject::connect(table, &QTableWidget::cellDoubleClicked,
                   [&](int, int) { applySelectedProfile(); });

  populateTable();
  RDDialog::show(&dlg);
}

void CaptureDialog::on_checkEnvironment_clicked()
{
  QStringList report;
  const bool isAdmin = IsRunningAsAdmin();
  report << tr("=== Privilege Status ===");
  if(isAdmin)
    report << tr("BreadUltra is running with Administrator privileges.");
  else
    report << tr("BreadUltra is running without Administrator privileges. If the game or launcher "
                 "runs elevated, Win32 error 5 (ACCESS_DENIED) / UIPI may block injection.");

  // Scan running processes for known conflicting graphics overlays/hooks.
  const QStringList knownOverlayExes = {
      QStringLiteral("rtss.exe"),        QStringLiteral("rtsshooksloader64.exe"), QStringLiteral("msiafterburner.exe"),
      QStringLiteral("nvidia overlay.exe"), QStringLiteral("nvsphelper64.exe"),   QStringLiteral("nvidia share.exe"),
      QStringLiteral("gameoverlayui.exe"),  QStringLiteral("gameoverlayui64.exe"), QStringLiteral("discord.exe"),
      QStringLiteral("obs64.exe"),          QStringLiteral("obs32.exe"),           QStringLiteral("overwolf.exe"),
      QStringLiteral("nahimicsvc64.exe"),   QStringLiteral("nahimicsvc32.exe"),    QStringLiteral("bdcam.exe"),
      QStringLiteral("fraps.exe"),          QStringLiteral("medal.exe"),           QStringLiteral("presentmon.exe"),
      QStringLiteral("specialk.exe"),       QStringLiteral("skif.exe"),            QStringLiteral("fpsmonitor.exe"),
  };

  QStringList foundOverlays;
  QProcessList processes = QProcessInfo::enumerate();
  for(const QProcessInfo &proc : processes)
  {
    QString lower = proc.name().toLower();
    if(knownOverlayExes.contains(lower))
      foundOverlays << QFormatStr("%1 (PID %2)").arg(proc.name()).arg(proc.pid());
  }

  report << QString();
  report << tr("=== Conflicting Overlays / Hooks ===");
  if(foundOverlays.isEmpty())
  {
    report << tr("No common conflicting overlay processes detected.");
  }
  else
  {
    report << tr("Detected running processes that may conflict with graphics capture hooks:");
    for(const QString &item : foundOverlays)
      report << QFormatStr("  - %1").arg(item);
    report << tr("Recommendation: close or temporarily disable these overlays if injection fails "
                 "or the game crashes on startup.");
  }

#if defined(Q_OS_WIN)
  report << QString();
  report << tr("=== Windows Vulkan Implicit Layers ===");
  QStringList thirdPartyLayers;
  bool rdcLayerActive = false;
  const QStringList regPaths = {
      QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Khronos\\Vulkan\\ImplicitLayers"),
      QStringLiteral("HKEY_CURRENT_USER\\SOFTWARE\\Khronos\\Vulkan\\ImplicitLayers"),
  };
  for(const QString &regPath : regPaths)
  {
    QSettings reg(regPath, QSettings::NativeFormat);
    for(const QString &key : reg.childKeys())
    {
      if(reg.value(key, 1).toInt() != 0)
        continue;
      QString lowerKey = key.toLower();
      if(lowerKey.contains(QStringLiteral("BreadCapture.json")) || lowerKey.contains(QStringLiteral("BreadCore.json")) ||
         lowerKey.contains(QStringLiteral("renderdoc.json")))
      {
        rdcLayerActive = true;
      }
      else
      {
        thirdPartyLayers << key;
      }
    }
  }
  report << (rdcLayerActive ? tr("BreadUltra Vulkan capture layer is registered and enabled.")
                            : tr("BreadUltra Vulkan capture layer is not enabled in the registry."));
  if(thirdPartyLayers.isEmpty())
  {
    report << tr("No enabled third-party Vulkan implicit layers detected.");
  }
  else
  {
    report << tr("Enabled third-party Vulkan implicit layers (%1):").arg(thirdPartyLayers.size());
    for(const QString &layer : thirdPartyLayers)
      report << QFormatStr("  - %1").arg(layer);
  }
#endif

  QString exePath = ui->exePath->text().trimmed();
  bool isUnrealTarget = false;
  bool isUnityTarget = false;
  if(!exePath.isEmpty())
  {
    QFileInfo exeInfo(exePath);
    QDir exeDir = exeInfo.absoluteDir();
    report << QString();
    report << tr("=== Target Directory Check ===");
    report << tr("Target: %1").arg(QDir::toNativeSeparators(exePath));

    QStringList proxyMatches;
    const QStringList proxyFilters = {QStringLiteral("dxgi.dll"),     QStringLiteral("d3d11.dll"),    QStringLiteral("d3d12.dll"),
                                      QStringLiteral("d3d9.dll"),     QStringLiteral("opengl32.dll"), QStringLiteral("vulkan-1.dll"),
                                      QStringLiteral("reshade*.dll"), QStringLiteral("specialk*.dll")};
    if(exeDir.exists())
    {
      for(const QString &f : exeDir.entryList(proxyFilters, QDir::Files))
        proxyMatches << f;
      isUnityTarget = exeDir.exists(QStringLiteral("UnityPlayer.dll"));
    }

    QString lowerExe = exePath.toLower();
    isUnrealTarget = lowerExe.contains(QStringLiteral("-win64-shipping.exe")) ||
                     lowerExe.contains(QStringLiteral("\\binaries\\win64\\")) ||
                     lowerExe.contains(QStringLiteral("/binaries/win64/"));

    if(proxyMatches.isEmpty())
    {
      report << tr("No local graphics proxy DLLs (such as ReShade or Special K) detected beside "
                   "the executable.");
    }
    else
    {
      report << tr("Local graphics proxy DLL(s) detected beside the executable: %1")
                    .arg(proxyMatches.join(QStringLiteral(", ")));
      report << tr("Recommendation: temporarily move or disable local proxy DLLs if capture hooks "
                   "are blocked or shadowed.");
    }

    if(isUnrealTarget)
      report << tr("Unreal Engine target detected. If DX12 capture is unstable, try diagnostic "
                   "arguments: -dx11 -windowed -nohmd");
    else if(isUnityTarget)
      report << tr("Unity target detected. Standard diagnostic arguments: -force-d3d11 "
                   "-screen-fullscreen 0");
  }

  QDialog dlg(this);
  dlg.setWindowTitle(tr("Capture Environment Check"));
  dlg.resize(740, 460);

  QVBoxLayout *root = new QVBoxLayout(&dlg);
  QPlainTextEdit *output = new QPlainTextEdit(&dlg);
  output->setReadOnly(true);
  output->setPlainText(report.join(QLatin1Char('\n')));
  root->addWidget(output, 1);

  QHBoxLayout *btnRow = new QHBoxLayout();
  if(!isAdmin)
  {
    QPushButton *elevateBtn = new QPushButton(tr("Restart as Administrator"), &dlg);
    QObject::connect(elevateBtn, &QPushButton::clicked, [&]() {
      QString capfile = QDir::temp().absoluteFilePath(QStringLiteral("elevate.cap"));
      bool wasChecked = ui->AutoStart->isChecked();
      ui->AutoStart->setChecked(false);
      SaveSettings(capfile);
      ui->AutoStart->setChecked(wasChecked);
      m_Ctx.Config().Save();
      if(RunProcessAsAdmin(qApp->applicationFilePath(), QStringList() << capfile))
      {
        dlg.accept();
        m_Ctx.Config().Close();
        m_Ctx.GetMainWindow()->Widget()->close();
      }
    });
    btnRow->addWidget(elevateBtn);
  }

  if(!exePath.isEmpty())
  {
    QString suggestedFlags = isUnityTarget ? QStringLiteral("-force-d3d11 -screen-fullscreen 0")
                                           : QStringLiteral("-dx11 -windowed -nohmd");
    QPushButton *appendFlagsBtn =
        new QPushButton(tr("Append Diagnostic Flags (%1)").arg(suggestedFlags), &dlg);
    QObject::connect(appendFlagsBtn, &QPushButton::clicked, [&]() {
      QString current = ui->cmdline->text().trimmed();
      for(const QString &flag : suggestedFlags.split(QLatin1Char(' '), QString::SkipEmptyParts))
      {
        if(!current.contains(flag, Qt::CaseInsensitive))
        {
          if(!current.isEmpty())
            current += QLatin1Char(' ');
          current += flag;
        }
      }
      ui->cmdline->setText(current);
      appendFlagsBtn->setEnabled(false);
    });
    btnRow->addWidget(appendFlagsBtn);
  }

  btnRow->addStretch(1);
  QPushButton *closeBtn = new QPushButton(tr("Close"), &dlg);
  QObject::connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
  btnRow->addWidget(closeBtn);
  root->addLayout(btnRow);

  RDDialog::show(&dlg);
}

void CaptureDialog::on_launch_clicked()
{
  Launch();
}

void CaptureDialog::on_processList_activated(const QModelIndex &index)
{
  Launch();
}

void CaptureDialog::SetSettings(CaptureSettings settings)
{
  SetInjectMode(settings.inject);

  ui->exePath->setText(settings.executable);
  ui->workDirPath->setText(settings.workingDir);
  ui->cmdline->setText(settings.commandLine);

  SetEnvironmentModifications(settings.environment);

  ui->AllowFullscreen->setChecked(settings.options.allowFullscreen);
  ui->AllowVSync->setChecked(settings.options.allowVSync);
  ui->HookIntoChildren->setChecked(settings.options.hookIntoChildren);
  ui->CaptureCallstacks->setChecked(settings.options.captureCallstacks);
  ui->CaptureCallstacksOnlyActions->setChecked(settings.options.captureCallstacksOnlyActions);
  ui->APIValidation->setChecked(settings.options.apiValidation);
  ui->RefAllResources->setChecked(settings.options.refAllResources);
  ui->CaptureAllCmdLists->setChecked(settings.options.captureAllCmdLists);
  ui->DelayForDebugger->setValue(settings.options.delayForDebugger);
  ui->VerifyBufferAccess->setChecked(settings.options.verifyBufferAccess);
  ui->AutoStart->setChecked(settings.autoStart);
  ui->SoftMemoryLimit->setValue(settings.options.softMemoryLimit);

  // force flush this state
  on_CaptureCallstacks_toggled(ui->CaptureCallstacks->isChecked());

  if(settings.numQueuedFrames > 0)
  {
    ui->queuedFrame->setValue(settings.queuedFrameCap);
    ui->numFrames->setValue(settings.numQueuedFrames);
    ui->queueFrameCap->setChecked(true);
  }
  else
  {
    ui->queuedFrame->setValue(0);
    ui->numFrames->setValue(0);
    ui->queueFrameCap->setChecked(false);
  }

  ui->monitorScriptPath->setText(settings.monitorScriptPath);

  if(settings.autoStart)
  {
    Launch();
  }
}

CaptureSettings CaptureDialog::Settings()
{
  CaptureSettings ret;

  ret.inject = IsInjectMode();

  ret.autoStart = ui->AutoStart->isChecked();

  ret.executable = ui->exePath->text();
  ret.workingDir = ui->workDirPath->text();
  ret.commandLine = GetCommandLine();

  ret.environment = m_EnvModifications;

  ret.options.allowFullscreen = ui->AllowFullscreen->isChecked();
  ret.options.allowVSync = ui->AllowVSync->isChecked();
  ret.options.hookIntoChildren = ui->HookIntoChildren->isChecked();
  ret.options.captureCallstacks = ui->CaptureCallstacks->isChecked();
  ret.options.captureCallstacksOnlyActions = ui->CaptureCallstacksOnlyActions->isChecked();
  ret.options.apiValidation = ui->APIValidation->isChecked();
  ret.options.refAllResources = ui->RefAllResources->isChecked();
  ret.options.captureAllCmdLists = ui->CaptureAllCmdLists->isChecked();
  ret.options.delayForDebugger = (uint32_t)ui->DelayForDebugger->value();
  ret.options.verifyBufferAccess = ui->VerifyBufferAccess->isChecked();
  ret.options.softMemoryLimit = (uint32_t)ui->SoftMemoryLimit->value();

  if(ui->queueFrameCap->isChecked())
  {
    ret.queuedFrameCap = (uint32_t)ui->queuedFrame->value();
    ret.numQueuedFrames = (uint32_t)ui->numFrames->value();
  }

  ret.monitorScriptPath = ui->monitorScriptPath->text();

  return ret;
}

void CaptureDialog::SaveSettings(const rdcstr &filename)
{
  QFile f(filename);
  if(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
  {
    QVariantMap values;
    values[lit("settings")] = (QVariant)Settings();
    SaveToJSON(values, f, JSON_ID, JSON_VER);
  }
  else
  {
    RDDialog::critical(this, tr("Error saving config"),
                       tr("Couldn't open path %1 for write.").arg(filename));
  }
}

void CaptureDialog::fillProcessList()
{
  m_ProcessModel->removeRows(0, m_ProcessModel->rowCount());

  QProcessList processes = QProcessInfo::enumerate();

  for(int i = 0; i < processes.count(); i++)
  {
    if(processes[i].pid() == qApp->applicationPid())
    {
      processes.removeAt(i);
      break;
    }
  }

  // no way of listing processes in Qt, fill with dummy data
  m_ProcessModel->insertRows(0, processes.size());

  int n = 0;
  for(const QProcessInfo &process : processes)
  {
    m_ProcessModel->setData(m_ProcessModel->index(n, 0), process.name());
    m_ProcessModel->setData(m_ProcessModel->index(n, 1), process.pid());
    m_ProcessModel->setData(m_ProcessModel->index(n, 2), process.windowTitle());
    n++;
  }
}

void CaptureDialog::SetExecutableFilename(const rdcstr &filename, bool remoteSelection)
{
  QString fn = filename;

  if(!m_Ctx.Replay().CurrentRemote().IsValid() && !remoteSelection)
    fn = QDir::toNativeSeparators(QFileInfo(fn).absoluteFilePath());

  ui->exePath->setText(fn);

  if(m_Ctx.Replay().CurrentRemote().IsValid())
  {
    // remove the filename itself before setting the last capture path. Try /, then \ as path
    // separator. If no separators are found, there is no path to set.
    int idx = fn.lastIndexOf(QLatin1Char('/'));
    if(idx >= 0)
    {
      fn = fn.mid(0, idx);
    }
    else
    {
      idx = fn.lastIndexOf(QLatin1Char('\\'));

      if(idx >= 0)
        fn = fn.mid(0, idx);
      else
        fn = QString();
    }

    m_Ctx.Replay().CurrentRemote().SetLastCapturePath(fn);
  }
  else if(!remoteSelection)
  {
    m_Ctx.Config().LastCapturePath = QFileInfo(fn).absolutePath();
    m_Ctx.Config().LastCaptureExe = QFileInfo(fn).fileName();
  }

  m_Ctx.Config().Save();
}

void CaptureDialog::SetWorkingDirectory(const rdcstr &dir)
{
  ui->workDirPath->setText(dir);
}

void CaptureDialog::SetCommandLine(const rdcstr &cmd)
{
  ui->cmdline->setText(cmd);
}

QString CaptureDialog::GetCommandLine()
{
  return ui->cmdline->text()
      .replace(QLatin1Char('\n'), QLatin1Char(' '))
      .replace(QLatin1Char('\r'), QLatin1Char(' '));
}

void CaptureDialog::LoadSettings(const rdcstr &filename)
{
  SetSettings(LoadSettingsFromDisk(filename));
}

CaptureSettings CaptureDialog::LoadSettingsFromDisk(const rdcstr &filename)
{
  QFile f(filename);
  if(f.open(QIODevice::ReadOnly | QIODevice::Text))
  {
    QVariantMap values;

    bool success = LoadFromJSON(values, f, JSON_ID, JSON_VER);

    if(success)
    {
      return CaptureSettings(values[lit("settings")]);
    }
    else
    {
      RDDialog::critical(this, tr("Error loading config"),
                         tr("Couldn't interpret settings in %1.").arg(filename));
    }
  }
  else
  {
    RDDialog::critical(this, tr("Error loading config"), tr("Couldn't open path %1.").arg(filename));
  }

  return CaptureSettings();
}

void CaptureDialog::UpdateGlobalHook()
{
  ui->globalGroup->setVisible(!IsInjectMode() && m_Ctx.Config().AllowGlobalHook &&
                              RENDERDOC_CanGlobalHook());

  if(ui->exePath->text().length() >= 4)
  {
    ui->toggleGlobal->setEnabled(true);
    QString text = tr("Global hooking is risky!\nBe sure you know what you're doing.");

    if(ui->toggleGlobal->isChecked())
      text += tr("\nEmergency restore @ %TEMP%\\Rdc_RestoreGlobalHook.reg");

    ui->globalLabel->setText(text);
  }
  else
  {
    ui->toggleGlobal->setEnabled(false);
    ui->globalLabel->setText(tr("Global hooking requires an executable path, or filename"));
  }
}

void CaptureDialog::UpdateRemoteHost()
{
  if(m_Ctx.Replay().CurrentRemote().Protocol() &&
     m_Ctx.Replay().CurrentRemote().Protocol()->GetProtocolName() == "adb")
    ui->cmdLineLabel->setText(tr("Intent Arguments"));
  else
    ui->cmdLineLabel->setText(tr("Command-line Arguments"));
}

void CaptureDialog::SetEnvironmentModifications(const rdcarray<EnvironmentModification> &modifications)
{
  m_EnvModifications = modifications;

  QString envModText;

  for(const EnvironmentModification &mod : modifications)
  {
    if(!envModText.isEmpty())
      envModText += lit(", ");

    envModText += GetDescription(mod);
  }

  ui->envVar->setText(envModText);
}

void CaptureDialog::WritePendingMonitorScript()
{
  QString pendingPath = QDir::temp().filePath(lit("rdcmonitor_pending.py"));

  // Always clean up any leftover pending file first
  QFile::remove(pendingPath);

  if(!m_Ctx.Config().CaptureDialog_ShowMonitorScript)
    return;

  QString scriptPath = ui->monitorScriptPath->text().trimmed();

  if(scriptPath.isEmpty())
    return;

  QFile scriptFile(scriptPath);
  if(!scriptFile.open(QIODevice::ReadOnly | QIODevice::Text))
    return;

  QByteArray content = scriptFile.readAll();
  scriptFile.close();

  QFile pendingFile(pendingPath);
  if(pendingFile.open(QIODevice::WriteOnly | QIODevice::Truncate))
  {
    pendingFile.write(content);
    pendingFile.close();
  }
}

void CaptureDialog::ApplyCustomInjectDLLSetting()
{
  QString customDll;
  if(m_Ctx.Config().CaptureDialog_ShowCustomInjectDLL)
    customDll = ui->customDllPath->text().trimmed();

  SDObject *setting = RENDERDOC_SetConfigSetting("Inject_CustomDLLPath");
  if(setting)
    setting->data.str = customDll.toUtf8().data();
}

void CaptureDialog::UpdateOptionalSettingsVisibility()
{
  const bool showMonitorScript = m_Ctx.Config().CaptureDialog_ShowMonitorScript;
  ui->monitorScriptLabel->setVisible(showMonitorScript);
  ui->monitorScriptPath->setVisible(showMonitorScript);
  ui->monitorScriptBrowse->setVisible(showMonitorScript);

  // Auto-discover the default script only when the feature is enabled.
  if(showMonitorScript && ui->monitorScriptPath->text().isEmpty())
  {
    QString defaultScript =
        QDir(QCoreApplication::applicationDirPath()).filePath(lit("rdcmonitor_autoload.py"));
    if(QFileInfo::exists(defaultScript))
      ui->monitorScriptPath->setText(defaultScript);
  }

  if(!showMonitorScript)
    // i18n-ignore: Temporary API monitor script filename.
    QFile::remove(QDir::temp().filePath(lit("rdcmonitor_pending.py")));

  const bool showCustomInjectDLL = m_Ctx.Config().CaptureDialog_ShowCustomInjectDLL;
  ui->customDllLabel->setVisible(showCustomInjectDLL);
  ui->customDllPath->setVisible(showCustomInjectDLL);
  ui->customDllBrowse->setVisible(showCustomInjectDLL);

  if(!showCustomInjectDLL)
    ApplyCustomInjectDLLSetting();
}

ICaptureConnection *CaptureDialog::Launch()
{
  ICaptureConnection *ret = NULL;
  WritePendingMonitorScript();
  ApplyCustomInjectDLLSetting();

  if(IsInjectMode())
  {
    QModelIndexList sel = ui->processList->selectionModel()->selectedRows();
    if(sel.size() == 1)
    {
      QModelIndex item = sel[0];

      QSortFilterProxyModel *model = (QSortFilterProxyModel *)ui->processList->model();

      item = model->mapToSource(item);

      QString name = m_ProcessModel->data(m_ProcessModel->index(item.row(), 0)).toString();
      uint32_t PID = m_ProcessModel->data(m_ProcessModel->index(item.row(), 1)).toUInt();

      m_InjectCallback(PID, Settings().environment, name, Settings().options,
                       [this, &ret](ICaptureConnection *live) {
                         if(ui->queueFrameCap->isChecked())
                           live->QueueCapture((int)ui->queuedFrame->value(),
                                              (int)ui->numFrames->value());
                         if(m_Ctx.Config().CaptureDialog_ShowMonitorScript)
                         {
                           QString scriptPath = ui->monitorScriptPath->text().trimmed();
                           if(!scriptPath.isEmpty())
                           {
                             LiveCapture *capture = qobject_cast<LiveCapture *>(live->Widget());
                             if(capture)
                               capture->SetMonitorScriptPath(scriptPath);
                           }
                         }
                         ret = live;
                       });
    }
    else
    {
      RDDialog::critical(this, tr("No process selected"),
                         tr("No process is selected to inject from the list above."));
    }
  }
  else
  {
    QString exe = ui->exePath->text().trimmed();

    if(exe.isEmpty())
    {
      RDDialog::critical(this, tr("No executable selected"),
                         tr("No program selected to launch, click browse next to 'Executable Path' "
                            "above to select the program to launch."));
      return NULL;
    }

    // for non-remote captures, check the executable locally
    if(!m_Ctx.Replay().CurrentRemote().IsValid())
    {
      if(!QFileInfo::exists(exe) && QStandardPaths::findExecutable(exe).isEmpty())
      {
        RDDialog::critical(
            this, tr("Invalid executable"),
            tr("Invalid executable: %1\nCan't locate this path or a matching executable in PATH")
                .arg(exe));
        return NULL;
      }
    }

    QString workingDir = ui->workDirPath->text();

    // for non-remote captures, check the directory locally
    if(!m_Ctx.Replay().CurrentRemote().IsValid())
    {
      if(!QDir(ui->workDirPath->text()).exists())
      {
        RDDialog::critical(
            this, tr("Invalid working directory"),
            tr("Invalid working directory: %1\nThis path does not exist").arg(workingDir));
        return NULL;
      }
    }

    QString cmdLine = GetCommandLine();

    SaveSettings(mostRecentFilename());

    PopulateMostRecent();

    if(m_Ctx.Replay().CurrentRemote().Protocol() &&
       m_Ctx.Replay().CurrentRemote().Protocol()->GetProtocolName() == "adb")
    {
      cmdLine = cmdLine.trimmed();

      if(!cmdLine.isEmpty() && cmdLine[0] != QLatin1Char('-'))
      {
        RDDialog::critical(this, tr("Invalid intent arguments"),
                           tr("Invalid intent arguments: %1\n"
                              "The intent arguments must include the full parameters e.g. "
                              "--es args \"my arguments\"")
                               .arg(cmdLine));
        return NULL;
      }
    }

    m_CaptureCallback(exe, workingDir, cmdLine, Settings().environment, Settings().options,
                      [this, &ret](ICaptureConnection *live) {
                        if(ui->queueFrameCap->isChecked())
                          live->QueueCapture((int)ui->queuedFrame->value(),
                                             (int)ui->numFrames->value());
                        if(m_Ctx.Config().CaptureDialog_ShowMonitorScript)
                        {
                          QString scriptPath = ui->monitorScriptPath->text().trimmed();
                          if(!scriptPath.isEmpty())
                          {
                            LiveCapture *capture = qobject_cast<LiveCapture *>(live->Widget());
                            if(capture)
                              capture->SetMonitorScriptPath(scriptPath);
                          }
                        }
                        ret = live;
                      });
  }

  return ret;
}
