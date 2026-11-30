#include "playlist.h"
#include "ui_playlist.h"

#include <QLabel>
#include <QPushButton>
#include <QHBoxLayout>
#include <QUrl>
#include <QFileInfo>
#include <QPainter>
#include <QStyledItemDelegate>

#include "guiutils.h"
#include "medialist.h"
#include "medialocator.h"
#include "playlistmodel.h"

namespace {
class QueueItemDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override
    {
        return QSize(160, 50);
    }
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const bool selected = option.state & QStyle::State_Selected;
        const bool hovered = option.state & QStyle::State_MouseOver;
        const QRect row = option.rect.adjusted(0, 1, 0, -1);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        p->setBrush(selected ? QColor("#393146") : hovered ? QColor("#272c39") : QColor("#191d27"));
        p->drawRoundedRect(row, 6, 6);
        if (option.state & QStyle::State_HasFocus) {
            p->setPen(QColor("#9a81b8"));
            p->setBrush(Qt::NoBrush);
            p->drawRoundedRect(row.adjusted(1, 1, -1, -1), 6, 6);
        }
        const QRect icon(row.left()+7, row.center().y()-14, 28, 28);
        p->setBrush(selected ? QColor("#52415f") : QColor("#2a2e3a"));
        p->setPen(Qt::NoPen);
        p->drawRoundedRect(icon, 6, 6);
        const bool network = index.data(PlaylistModel::NetworkStreamRole).toBool();
        p->setFont(QFont("FontAwesome", 10));
        p->setPen(QColor("#d1bfdc"));
        p->drawText(icon, Qt::AlignCenter, QChar(network ? 0xf0ac : 0xf008));

        const QString locator = index.data(PlaylistModel::LocatorRole).toString();
        QString name = index.data().toString();
        QString detail = QFileInfo(locator).suffix().toUpper();
        if (network) {
            const QUrl url(locator);
            name = MediaLocator::canPersist(locator) && !url.fileName().isEmpty()
                   ? url.fileName() : url.host();
            detail = url.scheme().toUpper() + QStringLiteral(" · ") + url.host();
        }
        const int textWidth = qMax(0, row.width()-50);
        QFont font = option.font;
        font.setPixelSize(13);
        p->setFont(font);
        p->setPen(QColor("#e6e6ef"));
        p->drawText(QRect(row.x()+44,row.y()+4,textWidth,21), Qt::AlignVCenter,
                    QFontMetrics(font).elidedText(name, Qt::ElideMiddle, textWidth));
        font.setPixelSize(11);
        p->setFont(font);
        p->setPen(QColor("#a6aabd"));
        p->drawText(QRect(row.x()+44,row.y()+25,textWidth,16), Qt::AlignVCenter, detail);
        p->restore();
    }
};
}

Playlist::Playlist(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::Playlist)
{
    ui->setupUi(this);
}

Playlist::~Playlist()
{
    delete ui;
}

bool Playlist::Init()
{
    if (!initUi() || !ui->List->Init()) {
        return false;
    }

    connectSignalSlots();
    setAcceptDrops(true);
    return true;
}

void Playlist::SetPlaylistModel(PlaylistModel *model)
{
    if (_model) disconnect(_model, nullptr, this, nullptr);
    _model = model;
    ui->List->setModel(model);
    auto update = [this, model] {
        const int count = model ? model->rowCount() : 0;
        _count->setText(QString::number(count));
        _empty->setVisible(count == 0);
    };
    if (model) {
        connect(model, &QAbstractItemModel::rowsInserted, this, update);
        connect(model, &QAbstractItemModel::rowsRemoved, this, update);
        connect(model, &QAbstractItemModel::modelReset, this, update);
    }
    update();
}

void Playlist::SetCurrentIndex(int row)
{
    if (!_model || row < 0 || row >= _model->rowCount()) {
        return;
    }
    ui->List->setCurrentIndex(_model->index(row, 0));
}

void Playlist::connectSignalSlots()
{
    connect(ui->List, &MediaList::SigAddFile, this, &Playlist::SigAddRequested);
    connect(ui->List, &MediaList::doubleClicked, this, [this](const QModelIndex &index) {
        if (index.isValid()) {
            emit SigPlayIndexRequested(index.row());
        }
    });
    connect(ui->List, &MediaList::SigRemoveFile, this, &Playlist::SigRemoveRequested);
    connect(ui->List, &MediaList::SigClearList, this, &Playlist::SigClearRequested);
}

bool Playlist::initUi()
{
    setObjectName("PlaylistPanel");
    setAttribute(Qt::WA_StyledBackground);
    setMinimumWidth(180);
    ui->verticalLayout->setContentsMargins(12, 15, 12, 8);
    ui->verticalLayout->setSpacing(14);
    auto *header = new QHBoxLayout;
    header->setSpacing(8);
    auto *heading = new QLabel(tr("播放列表"), this);
    heading->setObjectName("QueueHeading");
    _count = new QLabel(this);
    _count->setObjectName("QueueCount");
    auto *add = new QPushButton(this);
    add->setObjectName("QueueAdd");
    add->setFixedSize(28, 28);
    GuiUtils::SetIcon(add, 10, QChar(0xf067));
    add->setToolTip(tr("添加文件到列表"));
    add->setAccessibleName(add->toolTip());
    connect(add, &QPushButton::clicked, ui->List, &MediaList::addFile);
    header->addWidget(heading);
    header->addWidget(_count);
    header->addStretch();
    header->addWidget(add);
    ui->verticalLayout->insertLayout(0, header);

    ui->List->setItemDelegate(new QueueItemDelegate(ui->List));
    ui->List->setMouseTracking(true);
    ui->List->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _empty = new QLabel(tr("拖入文件以添加到列表"), ui->List->viewport());
    _empty->setObjectName("QueueEmpty");
    _empty->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
    _empty->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto *emptyLayout = new QVBoxLayout(ui->List->viewport());
    emptyLayout->setContentsMargins(0, 30, 0, 0);
    emptyLayout->addWidget(_empty);
    setStyleSheet(GuiUtils::LoadQss(":/res/qss/playlist.css"));
    return true;
}

void Playlist::dropEvent(QDropEvent *event)
{
    const QList<QUrl> urls = event->mimeData()->urls();
    for (const QUrl &url : urls) {
        emit SigAddRequested(url.toLocalFile());
    }
}

void Playlist::dragEnterEvent(QDragEnterEvent *event)
{
    event->acceptProposedAction();
}
