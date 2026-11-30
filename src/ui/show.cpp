#include "show.h"
#include "ui_show.h"
#include <QDebug>
#include <QtMath>
#include <QMutex>
#include <QMenu>
#include <QVBoxLayout>
#include <QPropertyAnimation>
#include <QGraphicsOpacityEffect>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <cmath>
#include "guiutils.h"
#include "playbackbackend.h"


namespace {
// Scalable landscape for the idle surface. SDL owns the separate playback surface.
class WelcomePanel final : public QWidget
{
public:
    using QWidget::QWidget;
protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        QLinearGradient sky(0, 0, width() * .8, height());
        sky.setColorAt(0, QColor("#232337"));
        sky.setColorAt(.56, QColor("#4e425b"));
        sky.setColorAt(1, QColor("#b87972"));
        p.fillRect(rect(), sky);

        const QPointF sun(width() * .74, height() * .36);
        const qreal radius = qMin(width(), height()) * .155;
        QRadialGradient glow(sun, radius * 2.6);
        glow.setColorAt(0, QColor(255, 188, 142, 100));
        glow.setColorAt(1, Qt::transparent);
        p.fillRect(rect(), glow);
        QLinearGradient light(sun - QPointF(0, radius), sun + QPointF(0, radius));
        light.setColorAt(0, QColor("#ffdeaf"));
        light.setColorAt(1, QColor("#e69b8d"));
        p.setPen(Qt::NoPen);
        p.setBrush(light);
        p.drawEllipse(sun, radius, radius);

        // Each ridge has a different silhouette, with contours following the foreground.
        auto ridge = [&](double elevation, double phase, double slope, const QColor &color, int contours) {
            QPainterPath edge;
            for (int i = 0; i <= 180; ++i) {
                const double x = i / 180.0;
                const double y = elevation + slope * x + .076 * std::sin(6.1*x + phase)
                               + .028 * std::sin(14*x + phase) + .009 * std::sin(33*x + phase);
                const QPointF point(x * width(), y * height());
                if (!i) edge.moveTo(point); else edge.lineTo(point);
            }
            QPainterPath land(edge);
            land.lineTo(width(), height());
            land.lineTo(0, height());
            land.closeSubpath();
            p.fillPath(land, color);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(242, 209, 219, 30), 1));
            p.drawPath(edge);
            p.setPen(QPen(QColor(219, 194, 214, 15), 1));
            for (int line = 1; line <= contours; ++line)
                p.drawPath(edge.translated(0, line * height() / 39.0));
        };
        ridge(.59, 1.1, -.19, QColor("#715a70"), 0);
        ridge(.55, 3.4, .06, QColor("#53465d"), 0);
        ridge(.71, .5, -.10, QColor("#383447"), 0);
        ridge(.72, 2.9, .12, QColor("#242636"), 8);

        QLinearGradient shade(0, 0, width() * .85, 0);
        shade.setColorAt(0, QColor(17, 18, 29, 178));
        shade.setColorAt(1, Qt::transparent);
        p.fillRect(rect(), shade);
    }
};
}
extern QMutex g_show_rect_mutex;

Show::Show(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::Show)
{
    ui->setupUi(this);
    //    接受拖拽事件，可以直接把视频文件拖动到播放界面开始播放
    setAcceptDrops(true);

    this->setAttribute(Qt::WA_OpaquePaintEvent);

    _nLastFrameWidth = 0;
    _nLastFrameHeight = 0;

    // 初始化提示标签（使用顶层窗口实现透明效果）
    _toastLabel = new QLabel(this);
    _toastLabel->setVisible(false);

    // 初始化定时器
    _toastTimer = new QTimer(this);
    _toastTimer->setSingleShot(true);

    // 初始化快捷键提示标签（居中显示）
    _shortcutHintLabel = new QLabel(this);
    _shortcutHintLabel->setVisible(false);

    // 初始化快捷键提示定时器
    _shortcutHintTimer = new QTimer(this);
    _shortcutHintTimer->setSingleShot(true);
}

Show::~Show()
{
    if (_pipWindow) {
        // 视频容器若仍在悬浮窗中，先归还给 Show，避免随悬浮窗一起被销毁
        ui->label->setParent(this);
        delete _pipWindow;
        _pipWindow = nullptr;
        _pipLayout = nullptr;
    }
    delete ui;
}


bool Show::Init(){

    if(initUi() == false) {
        return false;
    }
    if(connectionSignalSlots() == false) {
        return false;
    }

    return true;
}

void Show::SetPlaybackTarget(IPlaybackTarget *target)
{
    _playback_target = target;
}

WId Show::renderTarget() const
{
    return ui->label->winId();
}


void Show::dropEvent(QDropEvent *event)
{
    QList<QUrl> urls = event->mimeData()->urls();
    if(urls.isEmpty()) {
        return;
    }

    for(const QUrl& url: urls) {
        QString strFileName = url.toLocalFile();
        emit SigOpenFile(strFileName);
        //        如果拖拽了多个，我们只播放第一个文件，不过这个合理吗？
        break;
    }
}

void Show::dragEnterEvent(QDragEnterEvent *event)
{
    event->acceptProposedAction();
}

void Show::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);

    // 空闲时没有 SDL 渲染循环，必须由 Qt 主动绘制视频区域背景。
    QPainter painter(this);
    painter.fillRect(rect(), Qt::black);
}

void Show::resizeEvent(QResizeEvent *event)
{
    Q_UNUSED(event);
    ChangeShow();
}

bool Show::eventFilter(QObject *obj, QEvent *event)
{
    if (obj == ui->label) {
        switch (event->type()) {
        case QEvent::MouseMove:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::TouchBegin:
        case QEvent::TouchUpdate:
            emit SigUserInteraction();
            break;
        default:
            break;
        }

        switch (event->type()) {
        case QEvent::MouseButtonPress: {
            QMouseEvent *mouseEvent = static_cast<QMouseEvent *>(event);
            // 只有左键才切换播放状态，右键留给上下文菜单（查看播放信息等）
            if (mouseEvent->button() != Qt::LeftButton) {
                break;
            }
            if (_pipActive && _pipWindow) {
                // 画中画模式下按下先视为拖动起点，松开时未拖动才切换播放状态
                _pipDragging = true;
                _pipDragMoved = false;
                _pipDragOffset = mouseEvent->globalPosition().toPoint() - _pipWindow->pos();
                return true;
            }
            qDebug() << "Show::eventFilter - label clicked, toggle play/pause";
            emit SigTogglePlay();
            return true; // 事件已处理
        }
        case QEvent::MouseMove: {
            if (_pipActive && _pipDragging && _pipWindow) {
                QMouseEvent *mouseEvent = static_cast<QMouseEvent *>(event);
                _pipDragMoved = true;
                _pipUserMoved = true;
                _pipWindow->move(mouseEvent->globalPosition().toPoint() - _pipDragOffset);
                return true;
            }
            break;
        }
        case QEvent::MouseButtonRelease: {
            if (_pipActive && _pipDragging) {
                _pipDragging = false;
                if (!_pipDragMoved) {
                    emit SigTogglePlay();
                }
                _pipDragMoved = false;
                return true;
            }
            break;
        }
        default:
            break;
        }
    }
    return QWidget::eventFilter(obj, event);
}

bool Show::initUi(){
    //    加载qss
    setStyleSheet(GuiUtils::LoadQss(":/res/qss/show.css"));

    ui->label->clear();

    _welcome = new WelcomePanel(this);
    auto *layout = new QVBoxLayout(_welcome);
    layout->setContentsMargins(32, 16, 32, 30);
    layout->setSpacing(8);
    layout->addStretch();
    auto *heading = new QLabel(tr("选择要播放的视频"), _welcome);
    heading->setObjectName("WelcomeHeading");
    layout->addWidget(heading);
    auto *hint = new QLabel(tr("拖入视频文件，或打开网络流。"), _welcome);
    hint->setObjectName("DropHint");
    layout->addWidget(hint);
    layout->addSpacing(6);
    auto *actions = new QHBoxLayout;
    actions->setSpacing(8);
    auto *file = new QPushButton(tr("打开文件"), _welcome);
    auto *stream = new QPushButton(tr("打开网络流"), _welcome);
    file->setObjectName("OpenFile");
    stream->setObjectName("OpenStream");
    actions->addWidget(file);
    actions->addWidget(stream);
    actions->addStretch();
    layout->addLayout(actions);
    connect(file, &QPushButton::clicked, this, &Show::fileDialogRequested);
    connect(stream, &QPushButton::clicked, this, &Show::streamDialogRequested);
    showWelcome();

    const QString hintStyle = QStringLiteral(
        "QLabel { color: #f5effa; background: #2b2636; border: 1px solid #51465f; border-radius: 7px; }");
    _toastLabel->setStyleSheet(hintStyle);
    _toastLabel->setAlignment(Qt::AlignCenter);

    // 设置为顶层窗口，避免继承父控件的样式表和背景
    _toastLabel->setWindowFlags(Qt::ToolTip | Qt::FramelessWindowHint);
    _toastLabel->setAttribute(Qt::WA_TranslucentBackground, true);


    // 设置字体
    QFont font = _toastLabel->font();
    font.setPointSize(10);
    _toastLabel->setFont(font);

    // 设置快捷键提示标签样式（居中显示）
    _shortcutHintLabel->setStyleSheet(hintStyle);
    _shortcutHintLabel->setAlignment(Qt::AlignCenter);

    // 设置为顶层窗口，避免继承父控件的样式表和背景
    _shortcutHintLabel->setWindowFlags(Qt::ToolTip | Qt::FramelessWindowHint);
    _shortcutHintLabel->setAttribute(Qt::WA_TranslucentBackground, true);

    // 设置字体
    _shortcutHintLabel->setFont(font);
    ui->label->installEventFilter(this);
    return true;
}

bool Show::connectionSignalSlots()
{
    bool bRet = true;

    connect(_toastTimer, &QTimer::timeout, this, &Show::OnToastTimeout);
    connect(_shortcutHintTimer, &QTimer::timeout, this, &Show::OnShortcutHintTimeout);
    // 在视频画面上右键可切换画中画
    ui->label->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->label, &QWidget::customContextMenuRequested, this, &Show::OnVideoContextMenuRequested);

    return bRet;
}

QString Show::getCurrentFile(){
    return _current_file;
}


void Show::OnStartPlay(QString filename) {
    _welcome->hide();
    ui->label->show();
    _current_file = filename;
}
void Show::showWelcome()
{
    if (!_pipActive) ui->label->hide();
    _welcome->setGeometry(rect());
    _welcome->show();
    _welcome->raise();
}

void Show::OnFrameDimensionsChanged(int nFrameWidth, int nFrameHeight)
{
    qDebug() << "Show::OnFrameDimensionsChanged" << nFrameWidth << nFrameHeight;

    // 缓存机制，必须真的改变
    if (_nLastFrameWidth == nFrameWidth && _nLastFrameHeight == nFrameHeight) {
        return;
    }

    _nLastFrameWidth = nFrameWidth;
    _nLastFrameHeight = nFrameHeight;

    ChangeShow();
}

void Show::ChangeShow(){
    if (_welcome) _welcome->setGeometry(rect());
    if (_pipActive) {
        // 画中画模式下视频容器由悬浮窗布局管理，不再跟随 Show 尺寸
        return;
    }
    g_show_rect_mutex.lock();
    qDebug() << "Show::ChangeShow - size:" << width() << "x" << height() << "frame:" << _nLastFrameWidth << "x" << _nLastFrameHeight;
    // 让 label 铺满整个 Show widget，SDL 内部自行处理等比缩放和居中
    ui->label->setGeometry(0, 0, width(), height());
    ui->label->update();
    update();
    g_show_rect_mutex.unlock();
}

void Show::ShowToast(const QString &text)
{
    if (_toastLabel == nullptr) {
        return;
    }

    // 设置文本
    _toastLabel->setText(text);

    // 根据文本长度调整大小，添加一些边距
    QFontMetrics fm(_toastLabel->font());
    _toastLabel->setFixedSize(fm.horizontalAdvance(text) + 30, fm.height() + 16);  // 左右各15px，上下各8px的边距

    // 对于顶层窗口，需要计算全局位置并调用 show()
    // 将局部坐标转换为全局坐标（左上角位置）
    QPoint globalPos = this->mapToGlobal(QPoint(10, 10));
    _toastLabel->move(globalPos);

    // 显示标签并确保在最上层，但不获取焦点（避免影响键盘事件）
    _toastLabel->show();
    _toastLabel->raise();
    // 注意：不调用 activateWindow()，避免焦点转移

    // 启动定时器，2秒后隐藏
    _toastTimer->start(2000);
}

void Show::OnToastTimeout()
{
    if (_toastLabel) {
        _toastLabel->hide();  // 顶层窗口使用 hide()
    }
}

void Show::ShowShortcutHint(const QString &text)
{
    if (_shortcutHintLabel == nullptr) {
        return;
    }

    // 设置文本
    _shortcutHintLabel->setText(text);

    // 根据文本长度调整大小，添加一些边距
    QFontMetrics fm(_shortcutHintLabel->font());
    _shortcutHintLabel->setFixedSize(fm.horizontalAdvance(text) + 30, fm.height() + 16);  // 左右各15px，上下各8px的边距

    // 将文本显示在窗口正上方居中位置（距离顶部30px）
    int x = (this->width() - _shortcutHintLabel->width()) / 2;
    int y = 30; // 距离顶部30px
    QPoint globalPos = this->mapToGlobal(QPoint(x, y));
    _shortcutHintLabel->move(globalPos);

    // 显示标签并确保在最上层，但不获取焦点（避免影响键盘事件）
    _shortcutHintLabel->show();
    _shortcutHintLabel->raise();
    // 注意：不调用 activateWindow()，避免焦点转移

    // 启动定时器，2秒后隐藏
    _shortcutHintTimer->start(2000);
}


void Show::HideShortcutHint()
{
    if (_shortcutHintLabel) {
        _shortcutHintLabel->hide();
        _shortcutHintTimer->stop(); // 停止定时器
    }
}

void Show::OnShortcutHintTimeout()
{
    if (_shortcutHintLabel) {
        _shortcutHintLabel->hide();
    }
}

bool Show::IsPipActive() const
{
    return _pipActive;
}

void Show::SetPipActive(bool active)
{
    if (_pipActive == active) {
        return;
    }

    if (active) {
        if (!_pipWindow) {
            // 无边框、置顶的独立小窗；不随主窗口最小化
            _pipWindow = new QWidget(nullptr, Qt::Window | Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint);
            _pipWindow->setWindowTitle(tr("画中画"));
            _pipLayout = new QVBoxLayout(_pipWindow);
            _pipLayout->setContentsMargins(0, 0, 0, 0);
            _pipLayout->setSpacing(0);
        }

        // 把视频容器移入悬浮窗，winId 变化后由后端在新的原生窗口上重建渲染资源
        _pipLayout->addWidget(ui->label);
        ui->label->show();

        const int pipWidth = 360;
        int pipHeight = 203;
        if (_nLastFrameWidth > 0 && _nLastFrameHeight > 0) {
            pipHeight = qMax(120, pipWidth * _nLastFrameHeight / _nLastFrameWidth);
        }
        _pipWindow->resize(pipWidth, pipHeight);
        if (!_pipUserMoved) {
            const QPoint anchor = this->mapToGlobal(QPoint(this->width(), this->height()));
            _pipWindow->move(anchor - QPoint(pipWidth + 24, pipHeight + 24));
        }
        _pipWindow->show();
        _pipWindow->raise();
        // 先让布局确定视频容器的新尺寸，后端随后按该尺寸同步渲染区域
        _pipLayout->activate();
        _pipActive = true;
    } else {
        if (_pipWindow) {
            _pipWindow->hide();
        }
        ui->label->setParent(this);
        ui->label->show();
        _pipActive = false;
        if (!_welcome->isHidden()) ui->label->hide();
        ChangeShow();
    }

    // 播放会话保持不变，仅把渲染目标切换到视频容器当前所在的窗口
    if (_playback_target) {
        _playback_target->setRenderTarget(ui->label->winId());
    }

    emit SigPipActiveChanged(_pipActive);
}

void Show::OnVideoContextMenuRequested(const QPoint &pos)
{
    QMenu menu(this);
    QAction *act_pip = menu.addAction(_pipActive ? tr("退出画中画") : tr("画中画"));
    menu.addSeparator();
    QAction *act_media_info = menu.addAction(tr("播放信息"));

    QAction *selected = menu.exec(ui->label->mapToGlobal(pos));
    if (selected == act_pip) {
        SetPipActive(!_pipActive);
    } else if (selected == act_media_info) {
        emit SigMediaInfoRequested();
    }
}

void Show::keyReleaseEvent(QKeyEvent *event)
{

    int key = event->key();

    // 使用全局工具函数获取按键名称
    QString keyName = GuiUtils::GetKeyName(key);

    qDebug() << "Show::keyReleaseEvent:" << keyName;

    // 发送相应的信号（上下左右、空格、S已通过MainWindow全局QAction处理）
    switch (key) {
    case Qt::Key_Escape:
        emit SigExitFullScreen(); // ESC退出全屏
        break;
    default:
        break;
    }

    QWidget::keyReleaseEvent(event);
}
