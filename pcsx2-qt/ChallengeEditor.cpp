// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "ChallengeEditor.h"

#include "common/Error.h"
#include "pcsx2/Host.h"

#include <QtCore/QDataStream>
#include <QtCore/QMimeData>
#include <QtCore/QDir>
#include <QtCore/QUrl>
#include <QtGui/QDesktopServices>
#include <QtGui/QDrag>
#include <QtGui/QFont>
#include <QtGui/QFontMetrics>
#include <QtGui/QKeySequence>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>
#include <QtGui/QImage>
#include <QtGui/QPainterPath>
#include <QtGui/QPixmap>
#include <QtCore/QHash>
#include <QtCore/QSignalBlocker>
#include <QtGui/QShortcut>
#include <QtWidgets/QApplication>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QGridLayout>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QMenu>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QStyledItemDelegate>
#include <QtWidgets/QTabWidget>
#include <QtWidgets/QVBoxLayout>

#include <algorithm>

namespace
{
	enum Role
	{
		ROLE_ID = Qt::UserRole,
		ROLE_INPUT,
	};

	/// Palette groups by move ID (the game numbers a character's moves in this order).
	const char* GroupOf(u32 id)
	{
		if (id <= 152)
			return "NORMALS";
		if (id < 160)
			return "COMMAND NORMALS";
		if (id < 192)
			return "SPECIALS";
		if (id < 224)
			return "SUPERS";
		if (id < 256)
			return "SYSTEM MECHANICS";
		return "FOLLOW-UPS";
	}

	static constexpr u32 FOLLOW_UP_ID = 256; // first ID of the follow-up range (GroupOf)

	/// Colour of a kind of move (move buttons, tabs and combo steps); extras (ID 0) are grey.
	QColor GroupColor(u32 id)
	{
		if (id == 0)
			return QColor(0x9a, 0x90, 0x88);
		const std::string_view group = GroupOf(id);
		if (group == "NORMALS")
			return QColor(0x5f, 0xa8, 0xe8); // blue
		if (group == "COMMAND NORMALS")
			return QColor(0x3f, 0xc4, 0xb0); // teal
		if (group == "SPECIALS")
			return QColor(0xe8, 0x9a, 0x3c); // orange
		if (group == "FOLLOW-UPS")
			return QColor(0xb8, 0xd0, 0x4a); // yellow green
		if (group == "SUPERS")
			return QColor(0xe8, 0x4a, 0x68); // red
		return QColor(0xa8, 0x7c, 0xe0); // system mechanics: purple
	}

	/// Style of a button in a colour (border and tint), like the start window's buttons otherwise.
	QString ColorButtonStyle(const QColor& c)
	{
		return QStringLiteral("QPushButton { color: #ece6dc; background: rgba(%1, %2, %3, 34); border: 1px solid rgba(%1, %2, %3, 180); "
							  "padding: 6px 14px; font-size: 13px; font-weight: 600; }"
							  "QPushButton:hover { background: rgba(%1, %2, %3, 80); }"
							  "QPushButton:pressed { background: rgba(%1, %2, %3, 130); }")
			.arg(c.red())
			.arg(c.green())
			.arg(c.blue());
	}

	/// A dot in a colour, for the tabs.
	QIcon ColorDot(const QColor& c)
	{
		QPixmap pixmap(12, 12);
		pixmap.fill(Qt::transparent);
		QPainter painter(&pixmap);
		painter.setRenderHint(QPainter::Antialiasing);
		painter.setPen(Qt::NoPen);
		painter.setBrush(c);
		painter.drawEllipse(1, 1, 10, 10);
		return QIcon(pixmap);
	}

	/// Combo steps as tiles in the colour of their kind of move (selected: filled).
	class StepDelegate final : public QStyledItemDelegate
	{
	public:
		using QStyledItemDelegate::QStyledItemDelegate;

		QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
		{
			const QFontMetrics fm(TileFont(option.font));
			return QSize(fm.horizontalAdvance(index.data(Qt::DisplayRole).toString()) + 2 * PADDING_X + 2 * MARGIN,
				fm.height() + 2 * PADDING_Y + 2 * MARGIN);
		}

		void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
		{
			// Follow-ups ("~", see updatePreview) in the follow-up colour: some reuse the ID of another move.
			const bool follow_up = index.data(Qt::DisplayRole).toString().startsWith(QLatin1Char('~'));
			const QColor c = follow_up ? GroupColor(FOLLOW_UP_ID) : GroupColor(index.data(ROLE_ID).toUInt());
			const bool selected = option.state & QStyle::State_Selected;
			const bool hover = option.state & QStyle::State_MouseOver;
			const QRect r = option.rect.adjusted(MARGIN, MARGIN, -MARGIN - 1, -MARGIN - 1);
			painter->save();
			QColor fill = c;
			fill.setAlpha(selected ? 255 : (hover ? 80 : 34));
			QColor border = selected ? QColor(0xf3, 0xe7, 0xc4) : c;
			if (!selected)
				border.setAlpha(180);
			painter->fillRect(r, fill);
			painter->setPen(border);
			painter->drawRect(r);
			painter->setFont(TileFont(option.font));
			painter->setPen(selected ? QColor(0x1a, 0x0c, 0x14) : QColor(0xec, 0xe6, 0xdc));
			painter->drawText(r, Qt::AlignCenter, index.data(Qt::DisplayRole).toString());
			painter->restore();
		}

	private:
		static constexpr int MARGIN = 3;
		static constexpr int PADDING_X = 14;
		static constexpr int PADDING_Y = 6;

		static QFont TileFont(QFont font)
		{
			font.setPixelSize(13);
			font.setWeight(QFont::DemiBold);
			return font;
		}
	};

	/// A move of the palette as a button: click adds it to the combo, or drag it to a place in the combo (the
	/// drag carries the step like a dragged list item, so the combo list takes it as a drop).
	class MoveButton final : public QPushButton
	{
	public:
		MoveButton(const QString& text, u32 id, const QString& input, QWidget* parent)
			: QPushButton(text, parent)
			, m_id(id)
			, m_input(input)
		{
		}

	protected:
		void mousePressEvent(QMouseEvent* event) override
		{
			if (event->button() == Qt::LeftButton)
				m_press = event->position().toPoint();
			QPushButton::mousePressEvent(event);
		}

		void mouseMoveEvent(QMouseEvent* event) override
		{
			if (!(event->buttons() & Qt::LeftButton) ||
				(event->position().toPoint() - m_press).manhattanLength() < QApplication::startDragDistance())
			{
				QPushButton::mouseMoveEvent(event);
				return;
			}
			setDown(false); // a drag, not a click
			QByteArray data;
			QDataStream stream(&data, QIODevice::WriteOnly);
			QMap<int, QVariant> roles;
			roles[Qt::DisplayRole] = text();
			roles[ROLE_ID] = m_id;
			roles[ROLE_INPUT] = m_input;
			stream << 0 << 0 << roles; // row, column, item data: the format of QAbstractItemModel::mimeData
			QMimeData* mime = new QMimeData();
			mime->setData(QStringLiteral("application/x-qabstractitemmodeldatalist"), data);
			QDrag* drag = new QDrag(this);
			drag->setMimeData(mime);
			drag->setPixmap(grab());
			drag->exec(Qt::CopyAction);
		}

	private:
		u32 m_id;
		QString m_input;
		QPoint m_press;
	};
} // namespace

static QHash<QString, QPixmap> s_portraits; // UI thread: "<character>/<size>"

QPixmap ChallengeEditor::Portrait(const std::string& character, int size)
{
	const QString key = QStringLiteral("%1/%2").arg(QString::fromStdString(character)).arg(size);
	if (const auto it = s_portraits.constFind(key); it != s_portraits.constEnd())
		return *it;
	const qreal dpr = qApp->devicePixelRatio();
	const int px = qRound(size * dpr);
	QPixmap out(px, px);
	out.fill(Qt::transparent);
	QPainter painter(&out);
	painter.setRenderHint(QPainter::Antialiasing);
	painter.setRenderHint(QPainter::SmoothPixmapTransform);
	const QRectF r(0.5, 0.5, px - 1.0, px - 1.0);
	QPainterPath clip;
	clip.addRoundedRect(r, px * 0.14, px * 0.14);
	// The shipped square picture, else a mission select screenshot taken from the game.
	QImage shot(QString::fromStdString(Challenges::ShippedPortraitFile(character)));
	if (shot.isNull())
		shot = QImage(QString::fromStdString(Challenges::PortraitFile(character)));
	if (!shot.isNull())
	{
		// A screenshot: the face at the top left of the mission select screen (4:3 picture of any size).
		QImage face = shot;
		if (shot.width() != shot.height())
		{
			const int side = std::min(qRound(shot.width() * 0.195), qRound(shot.height() * 0.26));
			face = shot.copy(qRound(shot.width() * 0.04), qRound(shot.height() * 0.02), side, side);
		}
		painter.setClipPath(clip);
		painter.drawImage(r, face);
		painter.setClipping(false);
	}
	else
	{
		// No screenshot yet: the initials (two letters; "Saber Alter" -> SA).
		const QString name = QString::fromStdString(character);
		const QStringList words = name.split(QLatin1Char(' '), Qt::SkipEmptyParts);
		const QString initials = (words.size() > 1 ? QString(words[0][0]) + words[1][0] : name.left(2)).toUpper();
		painter.fillPath(clip, QColor(0x3a, 0x1a, 0x26));
		QFont font = painter.font();
		font.setPixelSize(std::max(8, px * 2 / 5));
		font.setBold(true);
		painter.setFont(font);
		painter.setPen(QColor(0xe9, 0xe2, 0xd6));
		painter.drawText(r, Qt::AlignCenter, initials);
	}
	painter.setPen(QPen(QColor(0xc8, 0xa2, 0x4a), std::max(1.0, dpr)));
	painter.drawPath(clip);
	painter.end();
	out.setDevicePixelRatio(dpr);
	s_portraits.insert(key, out);
	return out;
}

void ChallengeEditor::ClearPortraits()
{
	s_portraits.clear();
}

void ChallengeEditor::syncNotation()
{
	if (m_motion->isChecked() == PictureNotation())
		return;
	const QSignalBlocker block(m_motion);
	m_motion->setChecked(PictureNotation());
	fillPalette();
	updatePreview();
}

void ChallengeEditor::refreshPortraits()
{
	m_character->setIconSize(QSize(24, 24));
	for (int i = 0; i < m_character->count(); i++)
		m_character->setItemIcon(i, QIcon(Portrait(m_character->itemText(i).toStdString(), 24)));
}

bool ChallengeEditor::PictureNotation()
{
	return Host::GetBaseBoolSettingValue("Launcher", "ChallengePictures", true);
}

QString ChallengeEditor::InputText(const std::string& input)
{
	return PictureNotation() ? ArrowText(input) : NumpadText(input);
}

QString ChallengeEditor::NumpadText(const std::string& input)
{
	Challenges::Notation n;
	if (Challenges::ParseInput(input, &n) && !n.marker.empty())
		return QStringLiteral("[%1]").arg(QString::fromStdString(n.marker));
	return QString::fromStdString(input);
}

QString ChallengeEditor::ArrowText(const std::string& input)
{
	Challenges::Notation n;
	if (!Challenges::ParseInput(input, &n))
		return QString::fromStdString(input);
	if (!n.marker.empty())
		return QStringLiteral("[%1]").arg(QString::fromStdString(n.marker));
	static const char* arrows[] = {"", "↙", "↓", "↘", "←", "", "→", "↖", "↑", "↗"};
	QString s;
	if (n.jump)
		s += QStringLiteral("j.");
	for (const char d : n.directions)
		s += QString::fromUtf8(arrows[d - '0']);
	s += QString::fromStdString(n.buttons); // A / B / C, e.g. "AB" for a throw
	return s;
}

ChallengeEditor::ChallengeEditor(QWidget* parent)
	: QDialog(parent, Qt::Window)
{
	setWindowTitle(tr("Challenge editor"));
	setMinimumSize(860, 600);
	// The start window's style sheet applies to this window too (child widget); only the background is its own.
	setObjectName(QStringLiteral("ChallengeEditor"));
	setAttribute(Qt::WA_StyledBackground, true);
	setStyleSheet(QStringLiteral("#ChallengeEditor { background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #0d0a10, "
								 "stop:0.55 #1a0c14, stop:1 #330d18); } #ChallengeEditor QLabel { color: #e9e2d6; }"
								 "QTabWidget::pane { border: none; }"
								 "QTabBar::tab { color: #cfc6b8; background: rgba(255, 255, 255, 12); border: 1px solid "
								 "rgba(200, 162, 74, 70); padding: 6px 12px; margin-right: 3px; font-size: 12px; font-weight: 600; }"
								 "QTabBar::tab:selected { color: #1a0c14; background: #c8a24a; border-color: #e0c27a; }"
								 "QTabBar::tab:hover:!selected { background: rgba(200, 162, 74, 50); }"
								 "QMenu { background: #1a0c14; color: #e9e2d6; border: 1px solid rgba(200, 162, 74, 140); padding: 4px; }"
								 "QMenu::item { padding: 7px 24px 7px 14px; font-size: 13px; }"
								 "QMenu::item:selected { background: #c8a24a; color: #1a0c14; }"
								 "QMenu::separator { height: 1px; background: rgba(200, 162, 74, 70); margin: 3px 6px; }"
								 // The combo: its steps look like the move buttons, left to right and top to bottom.
								 "QListWidget#ComboSteps { background: rgba(0, 0, 0, 60); border: 1px solid rgba(200, 162, 74, 40); "
								 "padding: 6px; outline: none; }"
								 ""));

	QVBoxLayout* root = new QVBoxLayout(this);
	root->setContentsMargins(20, 16, 20, 14);
	root->setSpacing(10);

	// ---- Challenge: character, which one, name, description, difficulty ----
	QGridLayout* head = new QGridLayout();
	head->setHorizontalSpacing(10);
	head->setVerticalSpacing(6);
	head->addWidget(new QLabel(tr("Character"), this), 0, 0);
	m_character = new QComboBox(this);
	for (const Challenges::Character& c : Challenges::Characters())
		m_character->addItem(QString::fromUtf8(c.name));
	refreshPortraits();
	head->addWidget(m_character, 0, 1);
	head->addWidget(new QLabel(tr("Challenge"), this), 0, 2);
	m_existing = new QComboBox(this);
	m_existing->setToolTip(tr("Open a challenge of this character, or start a new one."));
	head->addWidget(m_existing, 0, 3);
	head->addWidget(new QLabel(tr("Name"), this), 1, 0);
	m_name = new QLineEdit(this);
	m_name->setMaxLength(100);
	head->addWidget(m_name, 1, 1);
	head->addWidget(new QLabel(tr("Difficulty"), this), 1, 2);
	m_difficulty = new QComboBox(this);
	m_difficulty->addItem(QStringLiteral("-"));
	for (int i = 1; i <= 5; i++)
		m_difficulty->addItem(QString(i, QChar(0x2605)) + QString(5 - i, QChar(0x2606)));
	head->addWidget(m_difficulty, 1, 3);
	head->addWidget(new QLabel(tr("Description"), this), 2, 0);
	m_description = new QLineEdit(this);
	m_description->setMaxLength(200);
	head->addWidget(m_description, 2, 1, 1, 3);
	head->setColumnStretch(1, 1);
	head->setColumnStretch(3, 1);
	root->addLayout(head);

	// ---- Extras: notation shown on the bar between the hits, not checked by the game. Buttons under the combo's
	// title (they belong to the combo), the same for every character and move tab. ----
	QGridLayout* extras = new QGridLayout();
	extras->setHorizontalSpacing(6);
	extras->setVerticalSpacing(6);
	int extra_index = 0;
	for (const Challenges::MarkerInfo& m : Challenges::Markers())
	{
		const QString input = QString::fromUtf8(m.input);
		QPushButton* b = new QPushButton(QStringLiteral("%1   %2").arg(input.toUpper(), tr(m.meaning)), this);
		b->setStyleSheet(ColorButtonStyle(GroupColor(0)));
		b->setCursor(Qt::PointingHandCursor);
		b->setToolTip(tr("Adds \"%1\" to the combo (after the selected step, or at the end). Shown on the bar; the game "
						 "cannot check it (no hit). It is dimmed when the next hit lands.")
						  .arg(input));
		connect(b, &QPushButton::clicked, this, [this, input]() { insertStep(0u, input.toStdString()); });
		extras->addWidget(b, extra_index / 4, extra_index % 4);
		extra_index++;
	}

	// ---- Palette (one tab per kind of move) and combo ----
	QHBoxLayout* body = new QHBoxLayout();
	body->setSpacing(14);
	QVBoxLayout* left = new QVBoxLayout();
	QHBoxLayout* moves_header = new QHBoxLayout();
	QLabel* moves_label = new QLabel(tr("MOVES  -  click to add (after the selected step), or drag into the combo"), this);
	moves_label->setObjectName(QStringLiteral("Section"));
	moves_header->addWidget(moves_label, 1);
	m_motion = new QCheckBox(tr("Motion notation"), this);
	m_motion->setToolTip(tr("Arrows (%1) instead of numpad notation (236B), here and on the challenge page (also in "
							"Settings).").arg(ArrowText("236B")));
	m_motion->setChecked(PictureNotation());
	connect(m_motion, &QCheckBox::toggled, this, [this](bool on) {
		Host::SetBaseBoolSettingValue("Launcher", "ChallengePictures", on);
		Host::CommitBaseSettingChanges();
		fillPalette();
		updatePreview();
		Q_EMIT challengesChanged(); // the start window shows the steps of the chosen challenge too
	});
	moves_header->addWidget(m_motion);
	left->addLayout(moves_header);
	m_palette = new QTabWidget(this);
	m_palette->setDocumentMode(true);
	m_palette->setUsesScrollButtons(true);
	left->addWidget(m_palette, 1);
	body->addLayout(left, 1);

	QVBoxLayout* right = new QVBoxLayout();
	QLabel* combo_label = new QLabel(tr("COMBO  -  drag steps to reorder"), this);
	combo_label->setObjectName(QStringLiteral("Section"));
	right->addWidget(combo_label);
	QLabel* extras_hint = new QLabel(tr("Extras: shown on the bar, not checked by the game."), this);
	extras_hint->setObjectName(QStringLiteral("Hint"));
	right->addWidget(extras_hint);
	right->addLayout(extras);
	m_combo = new QListWidget(this);
	m_combo->setObjectName(QStringLiteral("ComboSteps"));
	m_combo->setItemDelegate(new StepDelegate(m_combo));
	m_combo->setMouseTracking(true);
	m_combo->setFlow(QListView::LeftToRight);
	m_combo->setWrapping(true);
	m_combo->setResizeMode(QListView::Adjust);
	m_combo->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	m_combo->setDragDropMode(QAbstractItemView::DragDrop);
	m_combo->setDefaultDropAction(Qt::MoveAction);
	m_combo->setSelectionMode(QAbstractItemView::SingleSelection);
	right->addWidget(m_combo, 1);
	QHBoxLayout* combo_tools = new QHBoxLayout();
	QPushButton* remove_step = new QPushButton(tr("Remove step"), this);
	remove_step->setObjectName(QStringLiteral("Tab"));
	combo_tools->addWidget(remove_step);
	QPushButton* clear_steps = new QPushButton(tr("Clear"), this);
	clear_steps->setObjectName(QStringLiteral("Tab"));
	combo_tools->addWidget(clear_steps);
	combo_tools->addStretch(1);
	QPushButton* undo_button = new QPushButton(tr("Undo"), this);
	undo_button->setObjectName(QStringLiteral("Tab"));
	undo_button->setToolTip(tr("Ctrl+Z"));
	combo_tools->addWidget(undo_button);
	QPushButton* redo_button = new QPushButton(tr("Redo"), this);
	redo_button->setObjectName(QStringLiteral("Tab"));
	redo_button->setToolTip(tr("Ctrl+Y"));
	combo_tools->addWidget(redo_button);
	connect(undo_button, &QPushButton::clicked, this, &ChallengeEditor::undo);
	connect(redo_button, &QPushButton::clicked, this, &ChallengeEditor::redo);
	right->addLayout(combo_tools);
	body->addLayout(right, 1);
	root->addLayout(body, 1);

	// ---- Preview, as the bar in the game: fixed height (three lines), scrolls for long combos ----
	m_preview = new QLabel(this);
	m_preview->setTextFormat(Qt::PlainText);
	m_preview->setWordWrap(true);
	m_preview->setAlignment(Qt::AlignTop | Qt::AlignLeft);
	m_preview->setContentsMargins(4, 2, 4, 2);
	QFont preview_font = m_preview->font();
	preview_font.setPixelSize(22);
	m_preview->setFont(preview_font);
	QScrollArea* preview_scroll = new QScrollArea(this);
	preview_scroll->setObjectName(QStringLiteral("PageScroll"));
	preview_scroll->setWidgetResizable(true);
	preview_scroll->setFrameShape(QFrame::NoFrame);
	preview_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	preview_scroll->setWidget(m_preview);
	preview_scroll->setFixedHeight(QFontMetrics(preview_font).lineSpacing() * 3 + 12);
	root->addWidget(preview_scroll);

	// ---- Actions ----
	QHBoxLayout* actions = new QHBoxLayout();
	QPushButton* new_button = new QPushButton(tr("New"), this);
	QPushButton* save_button = new QPushButton(tr("Save"), this);
	m_delete = new QPushButton(tr("Delete"), this);
	QPushButton* test_button = new QPushButton(tr("Test in game"), this);
	QPushButton* button_test = new QPushButton(tr("Button test"), this);
	button_test->setToolTip(tr("Starts the challenge in the game; each step lights up as soon as its move comes out, "
							   "hit or not. Wrong moves are ignored, it never clears. To check that the moves are recognised."));
	m_demo = new QPushButton(tr("Play demo"), this);
	m_demo->setToolTip(tr("Plays the inputs of the first clear of this challenge (saved when someone clears it). "
						  "It does not count as cleared. START stops it."));
	QPushButton* folder_button = new QPushButton(tr("Open folder"), this);
	folder_button->setToolTip(tr("The challenges folder (the .yaml files)."));
	QPushButton* close_button = new QPushButton(tr("Close"), this);
	for (QPushButton* b : {new_button, save_button, m_delete, folder_button, button_test, test_button, m_demo, close_button})
		b->setObjectName(QStringLiteral("Tab"));
	actions->addWidget(new_button);
	actions->addWidget(save_button);
	actions->addWidget(m_delete);
	actions->addWidget(folder_button);
	actions->addStretch(1);
	actions->addWidget(button_test);
	actions->addWidget(test_button);
	actions->addWidget(m_demo);
	actions->addWidget(close_button);
	root->addLayout(actions);
	m_status = new QLabel(this);
	m_status->setObjectName(QStringLiteral("Hint"));
	m_status->setTextFormat(Qt::PlainText);
	m_status->setWordWrap(true);
	root->addWidget(m_status);

	connect(m_character, &QComboBox::currentIndexChanged, this, &ChallengeEditor::onCharacterChanged);
	connect(m_existing, &QComboBox::activated, this, &ChallengeEditor::onExistingChosen);
	connect(remove_step, &QPushButton::clicked, this, &ChallengeEditor::removeSelectedStep);
	remove_step->setToolTip(tr("Del"));
	// Del / Backspace remove the selected step; Ctrl+Z / Ctrl+Y undo and redo changes of the combo (in a text
	// field they keep working on its text).
	for (const QKeySequence& key : {QKeySequence(QKeySequence::Delete), QKeySequence(Qt::Key_Backspace)})
		connect(new QShortcut(key, m_combo, nullptr, nullptr, Qt::WidgetShortcut), &QShortcut::activated, this, &ChallengeEditor::removeSelectedStep);
	connect(new QShortcut(QKeySequence::Undo, this), &QShortcut::activated, this, &ChallengeEditor::undo);
	connect(new QShortcut(QKeySequence::Redo, this), &QShortcut::activated, this, &ChallengeEditor::redo);
	connect(new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z), this), &QShortcut::activated, this, &ChallengeEditor::redo);
	connect(clear_steps, &QPushButton::clicked, this, [this]() {
		m_combo->clear();
		updatePreview();
	});
	// Drops from the palette and reordering change the model; refresh texts and preview afterwards.
	connect(m_combo->model(), &QAbstractItemModel::rowsInserted, this, [this]() { QMetaObject::invokeMethod(this, &ChallengeEditor::updatePreview, Qt::QueuedConnection); });
	connect(m_combo->model(), &QAbstractItemModel::rowsMoved, this, [this]() { QMetaObject::invokeMethod(this, &ChallengeEditor::updatePreview, Qt::QueuedConnection); });
	connect(new_button, &QPushButton::clicked, this, [this]() { newChallenge(m_character->currentText().toStdString()); });
	connect(save_button, &QPushButton::clicked, this, &ChallengeEditor::save);
	connect(m_delete, &QPushButton::clicked, this, &ChallengeEditor::remove);
	for (QPushButton* b : {test_button, button_test})
	{
		const bool is_button_test = (b == button_test);
		connect(b, &QPushButton::clicked, this, [this, is_button_test]() {
			const Challenges::Challenge c = current();
			if (std::none_of(c.steps.begin(), c.steps.end(), [](const Challenges::Step& st) { return st.id != 0; }))
			{
				setStatus(tr("Add at least one move first."), true);
				return;
			}
			Q_EMIT testRequested(c, is_button_test);
		});
	}
	connect(m_demo, &QPushButton::clicked, this, [this]() { Q_EMIT demoRequested(current()); });
	connect(close_button, &QPushButton::clicked, this, &QWidget::close);
	connect(folder_button, &QPushButton::clicked, this, []() {
		const QString folder = QString::fromStdString(Challenges::Folder());
		QDir().mkpath(folder);
		QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
	});

	newChallenge(Challenges::Characters().front().name);
}

void ChallengeEditor::newChallenge(const std::string& character)
{
	m_filling = true;
	m_character->setCurrentText(QString::fromStdString(character));
	m_original_file.clear();
	m_original_name.clear();
	m_name->clear();
	m_description->clear();
	m_difficulty->setCurrentIndex(0);
	m_combo->clear();
	m_filling = false;
	fillPalette();
	fillExisting();
	resetHistory();
	updatePreview();
	setStatus(tr("New challenge for %1. It is saved to custom.yaml.").arg(m_character->currentText()));
}

void ChallengeEditor::openChallenge(const Challenges::Challenge& challenge)
{
	m_filling = true;
	m_character->setCurrentText(QString::fromStdString(challenge.character));
	m_original_file = challenge.file;
	m_original_name = challenge.name;
	m_name->setText(QString::fromStdString(challenge.name));
	m_description->setText(QString::fromStdString(challenge.description));
	m_difficulty->setCurrentIndex(std::clamp(challenge.difficulty, 0, 5));
	m_combo->clear();
	for (const Challenges::Step& st : challenge.steps)
		addStep(st.id, st.input);
	m_filling = false;
	fillPalette();
	fillExisting();
	resetHistory();
	updatePreview();
	setStatus((challenge.file == "default.yaml") ?
				  tr("Built-in challenge (default.yaml): saving makes an edited copy in custom.yaml.") :
				  tr("From %1.").arg(QString::fromStdString(challenge.file)));
}

void ChallengeEditor::onCharacterChanged()
{
	if (m_filling)
		return;
	// Another character: the moves differ, so the combo starts over.
	newChallenge(m_character->currentText().toStdString());
}

void ChallengeEditor::fillExisting()
{
	std::vector<std::string> problems;
	m_all = Challenges::LoadFolder(Challenges::Folder(), &problems);
	m_existing->clear();
	m_existing->addItem(tr("(new challenge)"), -1);
	const std::string character = m_character->currentText().toStdString();
	for (size_t i = 0; i < m_all.size(); i++)
	{
		if (m_all[i].character != character)
			continue;
		m_existing->addItem(QStringLiteral("%1  (%2)").arg(QString::fromStdString(m_all[i].name), QString::fromStdString(m_all[i].file)),
			static_cast<int>(i));
		if (m_all[i].file == m_original_file && m_all[i].name == m_original_name)
			m_existing->setCurrentIndex(m_existing->count() - 1);
	}
	m_delete->setEnabled(!m_original_file.empty() && m_original_file != "default.yaml");
}

void ChallengeEditor::onExistingChosen()
{
	const int index = m_existing->currentData().toInt();
	if (index < 0 || index >= static_cast<int>(m_all.size()))
	{
		newChallenge(m_character->currentText().toStdString());
		return;
	}
	openChallenge(m_all[static_cast<size_t>(index)]);
}

void ChallengeEditor::fillPalette()
{
	// Keep the open tab when the character changes (if the new one has that kind of move).
	const QString open_tab = (m_palette->count() > 0) ? m_palette->tabText(m_palette->currentIndex()) : QString();
	while (m_palette->count() > 0)
	{
		QWidget* w = m_palette->widget(0);
		m_palette->removeTab(0);
		w->deleteLater();
	}

	// One page per kind of move: a grid of buttons, scrolled if a character has many moves of that kind.
	auto make_page = [this](const QString& title, const QIcon& icon) {
		QScrollArea* scroll = new QScrollArea(m_palette);
		scroll->setObjectName(QStringLiteral("PageScroll"));
		scroll->setWidgetResizable(true);
		scroll->setFrameShape(QFrame::NoFrame);
		scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		QWidget* inner = new QWidget(scroll);
		QGridLayout* grid = new QGridLayout(inner);
		grid->setContentsMargins(0, 8, 6, 0);
		grid->setHorizontalSpacing(6);
		grid->setVerticalSpacing(6);
		scroll->setWidget(inner);
		m_palette->addTab(scroll, icon, title);
		return grid;
	};
	static constexpr int COLUMNS = 4;

	m_moves = Challenges::LoadMoves(m_character->currentText().toStdString());
	const std::vector<Challenges::MoveEntry>& moves = m_moves;
	if (moves.empty())
	{
		QGridLayout* grid = make_page(tr("MOVES"), QIcon());
		QLabel* hint = new QLabel(tr("No moves measured for this character yet.\nRecord combos (mission select: Record) or use "
									 "the move log (F7)."));
		hint->setObjectName(QStringLiteral("Hint"));
		grid->addWidget(hint, 0, 0);
		grid->setRowStretch(1, 1);
		return;
	}
	// Follow-ups have no tab: they are chosen when their move is added (addMove). A follow-up ID without "after"
	// in the table goes with the specials.
	auto palette_group = [](const Challenges::MoveEntry& m) {
		if (m.name == "Holy Grail")
			return std::string_view("SUPERS"); // Gilgamesh's has an ID among the specials (170)
		const std::string_view group = GroupOf(m.id);
		return (group == "FOLLOW-UPS") ? std::string_view("SPECIALS") : group;
	};
	for (const char* group : {"NORMALS", "COMMAND NORMALS", "SPECIALS", "SUPERS", "SYSTEM MECHANICS"})
	{
		QGridLayout* grid = nullptr;
		int index = 0;
		for (const Challenges::MoveEntry& m : moves)
		{
			if (!m.after.empty() || palette_group(m) != group)
				continue;
			if (!grid)
				grid = make_page(tr(group), ColorDot(GroupColor(m.id)));
			const QString input = QString::fromStdString(m.input);
			QString text = InputText(m.input);
			if (!m.name.empty())
				text += QStringLiteral("  ") + QString::fromStdString(m.name);
			if (m.unsure)
				text += QStringLiteral("  (?)");
			const size_t follow_ups = followUps(m).size();
			if (follow_ups > 0)
				text += QStringLiteral("  ▾"); // has follow-ups: a click asks for one
			MoveButton* b = new MoveButton(text, m.id, input, grid->parentWidget());
			b->setStyleSheet(ColorButtonStyle(GroupColor(m.id)));
			b->setCursor(Qt::PointingHandCursor);
			// The other notation as tooltip, plus notes.
			QString tip = PictureNotation() ? NumpadText(m.input) : ArrowText(m.input);
			if (m.unsure)
				tip += tr(" (not confirmed yet)");
			if (!m.note.empty())
				tip += QStringLiteral("\n") + QString::fromStdString(m.note);
			if (follow_ups > 0)
				tip += QStringLiteral("\n") + tr("%n follow-up(s): a click lets you choose one.", nullptr, static_cast<int>(follow_ups));
			b->setToolTip(tip);
			const Challenges::MoveEntry* entry = &m;
			connect(b, &QPushButton::clicked, this, [this, entry, b]() { addMove(*entry, b); });
			grid->addWidget(b, index / COLUMNS, index % COLUMNS);
			index++;
		}
		if (grid)
		{
			for (int c = 0; c < COLUMNS; c++)
				grid->setColumnStretch(c, 1);
			grid->setRowStretch(grid->rowCount(), 1);
		}
	}
	for (int i = 0; i < m_palette->count(); i++)
	{
		if (m_palette->tabText(i) == open_tab)
			m_palette->setCurrentIndex(i);
	}
}

void ChallengeEditor::addStep(u32 id, const std::string& input, int row)
{
	QListWidgetItem* item = new QListWidgetItem();
	item->setData(ROLE_ID, id);
	item->setData(ROLE_INPUT, QString::fromStdString(input));
	item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled);
	if (row < 0)
		m_combo->addItem(item);
	else
		m_combo->insertItem(row, item);
	updatePreview();
}

std::vector<const Challenges::MoveEntry*> ChallengeEditor::followUps(const Challenges::MoveEntry& move) const
{
	// "after" names a move by ID, meaning the first entry with that ID: Saber's B after 214X has the ID of 236A,
	// but 236A's second hit does not follow that B.
	std::vector<const Challenges::MoveEntry*> result;
	const auto first = std::find_if(m_moves.begin(), m_moves.end(), [&move](const Challenges::MoveEntry& m) { return m.id == move.id; });
	if (first == m_moves.end() || &*first != &move)
		return result;
	for (const Challenges::MoveEntry& m : m_moves)
	{
		if (std::find(m.after.begin(), m.after.end(), move.id) != m.after.end())
			result.push_back(&m);
	}
	return result;
}

void ChallengeEditor::addMove(const Challenges::MoveEntry& move, QWidget* anchor)
{
	// The quick select: None (only this move) or one of its follow-ups. Escape on the first question adds nothing.
	auto choose = [this, anchor](const Challenges::MoveEntry& from, bool first) -> std::optional<const Challenges::MoveEntry*> {
		const std::vector<const Challenges::MoveEntry*> options = followUps(from);
		if (options.empty())
			return nullptr;
		QMenu menu(this);
		menu.addSection(tr("After %1").arg(InputText(from.input)));
		QAction* none = menu.addAction(first ? tr("None") : tr("None (stop here)"));
		menu.addSeparator();
		std::vector<QAction*> actions;
		for (size_t i = 0; i < options.size(); i++)
		{
			QString label = tr("Follow-up %1     %2").arg(i + 1).arg(InputText(options[i]->input));
			if (!options[i]->note.empty())
				label += QStringLiteral("     (%1)").arg(QString::fromStdString(options[i]->note));
			if (!followUps(*options[i]).empty())
				label += QStringLiteral("  ▸");
			actions.push_back(menu.addAction(label));
		}
		menu.setActiveAction(none);
		// The chosen entry from its own signal: exec() returns nothing when an entry is triggered another way
		// (keyboard shortcuts of screen readers, UI automation).
		QAction* chosen = nullptr;
		for (QAction* a : menu.actions())
		{
			connect(a, &QAction::triggered, &menu, [&chosen, &menu, a]() {
				chosen = a;
				menu.close();
			});
		}
		menu.exec(anchor->mapToGlobal(QPoint(0, anchor->height())));
		if (!chosen)
			return first ? std::nullopt : std::optional<const Challenges::MoveEntry*>(nullptr);
		for (size_t i = 0; i < actions.size(); i++)
		{
			if (actions[i] == chosen)
				return options[i];
		}
		return nullptr;
	};

	std::optional<const Challenges::MoveEntry*> next = choose(move, true);
	if (!next.has_value())
		return;
	insertStep(move.id, move.input);
	while (*next)
	{
		const Challenges::MoveEntry* follow = *next;
		insertStep(follow->id, follow->input);
		next = choose(*follow, false);
	}
}

void ChallengeEditor::insertStep(u32 id, const std::string& input)
{
	// After the selected step (so a move or a cancel can go between two steps without dragging), else at the end.
	// The new step becomes the selected one, so further clicks follow it in order.
	const QList<QListWidgetItem*> selected = m_combo->selectedItems();
	const int row = selected.isEmpty() ? m_combo->count() : m_combo->row(selected.first()) + 1;
	addStep(id, input, (row < m_combo->count()) ? row : -1);
	m_combo->setCurrentRow(std::min(row, m_combo->count() - 1));
	m_combo->scrollToItem(m_combo->currentItem());
}

void ChallengeEditor::updatePreview()
{
	// Item texts (also for steps dropped from the palette, which arrive with the palette's text).
	QStringList parts;
	for (int i = 0; i < m_combo->count(); i++)
	{
		QListWidgetItem* item = m_combo->item(i);
		const std::string input = item->data(ROLE_INPUT).toString().toStdString();
		const u32 id = item->data(ROLE_ID).toUInt();
		const bool follow_up = Challenges::IsFollowUp(m_moves, id, input);
		// The move's name (moves with the same notation, e.g. a Holy Grail super) on the tile.
		QString name;
		for (const Challenges::MoveEntry& m : m_moves)
		{
			if (m.id == id && m.input == input && !m.name.empty())
				name = QStringLiteral("  ") + QString::fromStdString(m.name);
		}
		item->setText((follow_up ? QStringLiteral("~") : QString()) + InputText(input) + name);
		item->setToolTip(follow_up ? tr("Step %1 (follow-up)").arg(i + 1) : tr("Step %1").arg(i + 1));
		// A follow-up joins its move with "~" (236A~236A), other steps are separated by arrows.
		if (follow_up && !parts.isEmpty())
			parts.back() += QStringLiteral("~") + InputText(input);
		else
			parts << InputText(input);
	}
	m_preview->setText(parts.isEmpty() ? tr("Empty combo.") : parts.join(QStringLiteral("  ›  ")));

	// History: every change of the combo (also drops and moves by drag) is one undo step.
	if (!m_filling && !m_restoring)
	{
		std::vector<Challenges::Step> steps = comboSteps();
		auto same = [](const std::vector<Challenges::Step>& a, const std::vector<Challenges::Step>& b) {
			return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
				[](const Challenges::Step& x, const Challenges::Step& y) { return x.id == y.id && x.input == y.input; });
		};
		if (!same(steps, m_last_steps))
		{
			m_undo.push_back(std::move(m_last_steps));
			if (m_undo.size() > 200)
				m_undo.erase(m_undo.begin());
			m_redo.clear();
			m_last_steps = std::move(steps);
		}
	}
	const Challenges::Challenge c = current();
	const bool demo = !c.steps.empty() && Challenges::HasDemo(c);
	m_demo->setEnabled(demo);
	m_demo->setToolTip(demo ? tr("Plays the inputs of a clear of this challenge. It does not count as cleared. START stops it.") :
	                          tr("No demo yet: clear this challenge once in the game (Test in game), then it has one."));
}

std::vector<Challenges::Step> ChallengeEditor::comboSteps() const
{
	std::vector<Challenges::Step> steps;
	for (int i = 0; i < m_combo->count(); i++)
	{
		const QListWidgetItem* item = m_combo->item(i);
		steps.push_back(Challenges::Step{item->data(ROLE_INPUT).toString().toStdString(), item->data(ROLE_ID).toUInt()});
	}
	return steps;
}

void ChallengeEditor::setComboSteps(const std::vector<Challenges::Step>& steps)
{
	m_restoring = true;
	m_combo->clear();
	for (const Challenges::Step& st : steps)
		addStep(st.id, st.input);
	m_last_steps = steps;
	updatePreview();
	// Queued refreshes from the model signals must not record the restore as a new change.
	QMetaObject::invokeMethod(this, [this]() { m_restoring = false; }, Qt::QueuedConnection);
}

void ChallengeEditor::resetHistory()
{
	m_undo.clear();
	m_redo.clear();
	m_last_steps = comboSteps();
}

void ChallengeEditor::undo()
{
	if (m_undo.empty())
		return;
	m_redo.push_back(comboSteps());
	std::vector<Challenges::Step> steps = std::move(m_undo.back());
	m_undo.pop_back();
	setComboSteps(steps);
}

void ChallengeEditor::redo()
{
	if (m_redo.empty())
		return;
	m_undo.push_back(comboSteps());
	std::vector<Challenges::Step> steps = std::move(m_redo.back());
	m_redo.pop_back();
	setComboSteps(steps);
}

void ChallengeEditor::removeSelectedStep()
{
	// The selected step (selection and current row can differ, e.g. after keyboard or automation).
	const QList<QListWidgetItem*> selected = m_combo->selectedItems();
	const int row = selected.isEmpty() ? m_combo->currentRow() : m_combo->row(selected.first());
	if (row < 0)
		return;
	delete m_combo->takeItem(row);
	// Keep a step selected, so Del can remove several in a row.
	if (m_combo->count() > 0)
		m_combo->setCurrentRow(std::min(row, m_combo->count() - 1));
	updatePreview();
}

Challenges::Challenge ChallengeEditor::current() const
{
	Challenges::Challenge c;
	c.character = m_character->currentText().toStdString();
	c.name = m_name->text().trimmed().toStdString();
	if (c.name.empty())
		c.name = "Untitled";
	c.description = m_description->text().trimmed().toStdString();
	c.difficulty = m_difficulty->currentIndex();
	c.file = m_original_file;
	for (int i = 0; i < m_combo->count(); i++)
	{
		const QListWidgetItem* item = m_combo->item(i);
		const std::string input = item->data(ROLE_INPUT).toString().toStdString();
		const u32 id = item->data(ROLE_ID).toUInt();
		c.steps.push_back(Challenges::Step{input, id, Challenges::IsFollowUp(m_moves, id, input)});
	}
	return c;
}

void ChallengeEditor::save()
{
	if (m_name->text().trimmed().isEmpty())
	{
		setStatus(tr("Give the challenge a name first."), true);
		m_name->setFocus();
		return;
	}
	Challenges::Challenge c = current();
	Error error;
	const std::string file = Challenges::SaveChallenge(c, m_original_file, m_original_name, &error);
	if (file.empty())
	{
		setStatus(tr("Not saved: %1").arg(QString::fromStdString(error.GetDescription())), true);
		return;
	}
	m_original_file = file;
	m_original_name = c.name;
	fillExisting();
	setStatus(tr("Saved to %1.").arg(QString::fromStdString(file)));
	Q_EMIT challengesChanged();
}

void ChallengeEditor::remove()
{
	if (m_original_file.empty() || m_original_file == "default.yaml")
		return;
	if (QMessageBox::question(this, windowTitle(), tr("Delete the challenge \"%1\" from %2?")
								  .arg(QString::fromStdString(m_original_name), QString::fromStdString(m_original_file))) !=
		QMessageBox::Yes)
	{
		return;
	}
	Error error;
	if (!Challenges::DeleteChallenge(m_original_file, m_character->currentText().toStdString(), m_original_name, &error))
	{
		setStatus(tr("Not deleted: %1").arg(QString::fromStdString(error.GetDescription())), true);
		return;
	}
	const QString name = QString::fromStdString(m_original_name);
	newChallenge(m_character->currentText().toStdString());
	setStatus(tr("Deleted \"%1\".").arg(name));
	Q_EMIT challengesChanged();
}

void ChallengeEditor::setStatus(const QString& text, bool error)
{
	m_status->setText(text);
	m_status->setStyleSheet(error ? QStringLiteral("color:#ff8080") : QString());
}

#include "moc_ChallengeEditor.cpp"
