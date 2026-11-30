#include "app/skill_editor.hpp"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QToolButton>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace lingxi {
namespace {
using namespace Qt::StringLiterals;

template <class Widget>
Widget* named(Widget* widget, const QString& name) {
    widget->setObjectName(name);
    return widget;
}

QLabel* text(const QString& value = {}) {
    auto* label = new QLabel(value);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

QLineEdit* input(const QString& name, int limit, const QString& placeholder = {}) {
    auto* edit = named(new QLineEdit, name);
    edit->setMaxLength(limit);
    edit->setPlaceholderText(placeholder);
    return edit;
}

QListWidget* choices(const QString& id, const QString& name) {
    auto* list = named(new QListWidget, id);
    list->setAccessibleName(name);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setWordWrap(true);
    return list;
}

QScrollArea* scroller(QWidget* contents) {
    auto* area = new QScrollArea;
    area->setWidget(contents);
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    return area;
}

void setText(QJsonObject& object, const QString& key, const QString& value) {
    if (value.trimmed().isEmpty()) object.remove(key);
    else object.insert(key, value);
}

QString actionName(const QString& action) {
    static const QHash<QString, QString> labels{
        {u"click"_s, u"点击"_s}, {u"hover"_s, u"悬停"_s}, {u"fill"_s, u"填写"_s},
        {u"keys"_s, u"按键"_s}, {u"copy"_s, u"复制"_s}, {u"paste"_s, u"粘贴"_s},
        {u"scroll"_s, u"滚动"_s}, {u"drag"_s, u"拖拽"_s}, {u"wait"_s, u"等待"_s},
        {u"submit"_s, u"确认后提交"_s}
    };
    return labels.value(action, u"录制操作"_s);
}

QString fieldName(const QJsonObject& document, const QString& id) {
    for (const auto& item : document.value(u"fields"_s).toArray()) {
        const auto field = item.toObject();
        if (field.value(u"id"_s).toString() == id) return field.value(u"label"_s).toString();
    }
    return {};
}

QString stepName(const QJsonObject& document, const QJsonObject& step) {
    auto name = step.value(u"label"_s).toString();
    if (name.startsWith(u"Edit #")) name.clear();
    if (name.isEmpty()) name = fieldName(document, step.value(u"field"_s).toString());
    return name.isEmpty() ? u"录制时的控件"_s : name;
}

QString stepTitle(const QJsonObject& document, const QJsonObject& step, int index) {
    return u"%1. %2 · %3"_s.arg(index + 1).arg(actionName(step.value(u"action"_s).toString()), stepName(document, step));
}

QString targetName(const QJsonObject& document, const QJsonObject& step) {
    const auto target = document.value(u"targets"_s).toObject().value(step.value(u"target"_s).toString()).toObject();
    if (target.value(u"kind"_s).toString() == u"browser") {
        const auto host = QUrl(target.value(u"url"_s).toString()).host();
        return host.isEmpty() ? u"录制网页"_s : u"网页 · %1"_s.arg(host);
    }
    const auto title = target.value(u"title"_s).toString();
    return title.isEmpty() ? QFileInfo(target.value(u"image"_s).toString()).completeBaseName() : title;
}

bool requiresApproval(const QJsonObject& step) {
    const auto locator = step.value(u"locator"_s).toObject();
    const auto kind = locator.value(u"kind"_s).toString();
    return kind == u"point" || kind == u"hostedPoint" ||
        locator.value(u"fingerprint"_s).toObject().value(u"type"_s).toString() == u"submit";
}

void fillChoices(QComboBox* combo, const QJsonArray& fields, const QString& selected, const QString& empty = {}) {
    combo->clear();
    if (!empty.isEmpty()) combo->addItem(empty, QString{});
    for (const auto& item : fields) {
        const auto field = item.toObject();
        combo->addItem(field.value(u"label"_s).toString(u"未命名资料项"_s), field.value(u"id"_s).toString());
    }
    combo->setCurrentIndex(combo->findData(selected));
}

QString statusForRule(const QJsonObject& rule, const QJsonObject& document) {
    if (rule.isEmpty()) return {};
    if (rule.value(u"locator"_s).toObject().value(u"readMode"_s).toString() == u"selectionState") {
        const auto state = rule.value(u"equals"_s).toString();
        if (state == u"selected") return u"核对项目已选中"_s;
        if (state == u"unselected") return u"核对项目未选中"_s;
    }
    const auto comparison = rule.value(u"contains"_s).toBool() ? u"包含"_s : u"等于"_s;
    if (rule.contains(u"field"_s)) {
        const auto name = fieldName(document, rule.value(u"field"_s).toString());
        if (rule.value(u"wholeValue"_s).toBool()) return u"结果包含完整的本次资料值「%1」"_s.arg(name);
        return u"结果%1本次的「%2」"_s.arg(comparison, name);
    }
    return u"结果%1「%2」"_s.arg(comparison, rule.value(u"equals"_s).toString().left(90));
}

int findRow(const QJsonObject& document, const QString& collection, const QString& id) {
    const auto entries = document.value(collection).toArray();
    for (int index = 0; index < entries.size(); ++index) {
        if (entries.at(index).toObject().value(u"id"_s).toString() == id) return index;
    }
    return -1;
}

QString suggestionKind(const QString& kind) {
    if (kind == u"field") return u"资料匹配"_s;
    if (kind == u"fieldReview") return u"资料待核对"_s;
    if (kind == u"verification") return u"结果验证"_s;
    if (kind == u"selection") return u"选中状态"_s;
    if (kind == u"observedResult") return u"观察到的结果"_s;
    if (kind == u"submit") return u"提交确认"_s;
    if (kind == u"needsReview") return u"缺少证据"_s;
    return {};
}

void appendControl(QComboBox* combo, const QString& label, const QJsonValue& locator, const QString& target) {
    if (locator.toObject().isEmpty() && locator.toString().isEmpty()) return;
    QJsonObject value{{u"locator"_s, locator}, {u"target"_s, target}};
    for (int i = 0; i < combo->count(); ++i) {
        if (combo->itemData(i).toJsonObject() == value) return;
    }
    combo->addItem(label, value);
}

const auto editorStyle = R"(
QWidget#skillEditor { background: #fbfcfa; }
QLabel#skillRevision { color: #14675b; font-weight: 600; }
QLabel#skillSectionTitle { color: #173a34; font-size: 16px; font-weight: 600; }
QLabel#skillStepAction { color: #15594c; font-size: 17px; font-weight: 600; }
QLabel#skillVerifySummary { color: #526660; }
QWidget#skillEditHeader { background: #edf4ef; border-radius: 8px; }
QLineEdit#skillNameEditor { font-size: 22px; font-weight: 600; padding: 6px 8px; }
QListWidget#skillSteps, QListWidget#skillFields { background: #f2f5f1; border: 1px solid #d6e0d9; border-radius: 8px; padding: 4px; }
QListWidget#skillSteps::item, QListWidget#skillFields::item { min-height: 35px; padding: 5px 8px; color: #233b34; }
QListWidget#skillSteps::item:selected, QListWidget#skillFields::item:selected { background: #cce6d9; color: #153d31; border-radius: 5px; }
QWidget#skillEditor QLineEdit, QWidget#skillEditor QComboBox { min-height: 26px; border: 1px solid #b4c5bb; border-radius: 5px; }
QWidget#skillEditor QLineEdit:focus, QWidget#skillEditor QComboBox:focus { border: 2px solid #147667; }
QWidget#skillSuggestionCard { background: #f1f6f2; border: 1px solid #d8e7dd; border-radius: 6px; }
QWidget#skillSuggestionCard[missing="true"] { background: #fff5e5; border: 1px solid #dfc497; }
QLabel#skillSuggestionUsefulHeading { color: #176052; font-weight: 600; font-size: 15px; }
QLabel#skillSuggestionMissingHeading { color: #754816; font-weight: 600; font-size: 15px; }
QLabel#skillSuggestionKind { color: #385f54; font-size: 12px; }
QLabel#skillSuggestionKind[missing="true"] { color: #7b4b18; }
QLabel[suggestionTitle="true"] { color: #193c32; font-weight: 600; }
QLabel#skillSuggestionDescription { color: #405b52; }
)";

} // namespace

SkillEditor::SkillEditor(std::function<void()> changed, std::function<void()> recordNew, QWidget* parent)
    : QWidget(parent), changed_(std::move(changed)) {
    setObjectName(u"skillEditor"_s);
    setAttribute(Qt::WA_StyledBackground);
    setStyleSheet(QString::fromLatin1(editorStyle));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 4, 2, 4);
    empty_ = new QWidget;
    auto* emptyLayout = new QVBoxLayout(empty_);
    emptyLayout->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(named(text(u"打开一个流程开始编辑"_s), u"skillSectionTitle"_s), 0, Qt::AlignHCenter);
    emptyLayout->addWidget(text(u"从左边选择已有流程，也可以录制一段新操作。"_s), 0, Qt::AlignHCenter);
    auto* newRecording = new QPushButton(u"录制新流程"_s);
    emptyLayout->addWidget(newRecording, 0, Qt::AlignHCenter);
    connect(newRecording, &QPushButton::clicked, this, std::move(recordNew));
    layout->addWidget(empty_, 1);

    body_ = new QWidget;
    auto* bodyLayout = new QVBoxLayout(body_);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(12);
    auto* identity = named(new QWidget, u"skillEditHeader"_s);
    auto* header = new QVBoxLayout(identity);
    header->setContentsMargins(14, 10, 14, 12);
    auto* top = new QHBoxLayout;
    name_ = input(u"skillNameEditor"_s, 120, u"给流程起个名字"_s);
    name_->setAccessibleName(u"流程名称"_s);
    revision_ = named(text(), u"skillRevision"_s);
    top->addWidget(name_, 1);
    top->addWidget(revision_);
    header->addLayout(top);
    description_ = input(u"skillDescription"_s, 500, u"使用说明（可选）"_s);
    description_->setAccessibleName(u"使用说明"_s);
    header->addWidget(description_);
    bodyLayout->addWidget(identity);

    kinds_ = named(new QTabWidget, u"skillEditorSections"_s);
    stepsPage_ = buildSteps();
    fieldsPage_ = buildFields();
    suggestionsPage_ = buildSuggestions();
    kinds_->addTab(stepsPage_, u"操作步骤"_s);
    kinds_->addTab(fieldsPage_, u"填写资料"_s);
    bodyLayout->addWidget(kinds_, 1);
    layout->addWidget(body_, 1);
    connect(name_, &QLineEdit::textChanged, this, [this](const QString& value) {
        if (populating_ || document_.isEmpty()) return;
        document_.insert(u"name"_s, value);
        changed_();
    });
    connect(description_, &QLineEdit::textChanged, this, [this](const QString& value) {
        if (populating_ || document_.isEmpty()) return;
        setText(document_, u"description"_s, value);
        changed_();
    });
    setDocument({});
}

QWidget* SkillEditor::buildSuggestions() {
    auto* page = named(new QWidget(kinds_), u"skillSuggestionsPage"_s);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addWidget(text(u"请检查灵犀根据演示整理的建议。确认流程符合预期后，点击保存。"_s));
    auto* content = new QWidget;
    suggestionsLayout_ = new QVBoxLayout(content);
    suggestionsLayout_->setContentsMargins(0, 4, 5, 6);
    suggestionsLayout_->setSpacing(8);
    suggestionsLayout_->setAlignment(Qt::AlignTop);
    layout->addWidget(scroller(content), 1);
    page->hide();
    return page;
}

void SkillEditor::setSuggestions(const QJsonArray& suggestions) {
    while (auto* item = suggestionsLayout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    for (const bool showMissing : {true, false}) {
        bool hasHeading = false;
        for (const auto& value : suggestions) {
            const auto suggestion = value.toObject();
            const auto kind = suggestion.value(u"kind"_s).toString();
            const auto heading = suggestionKind(kind);
            const auto title = suggestion.value(u"title"_s).toString();
            const bool missing = kind == u"needsReview" || kind == u"fieldReview";
            if (heading.isEmpty() || title.isEmpty() || missing != showMissing) continue;
            if (!hasHeading) {
                suggestionsLayout_->addWidget(named(text(showMissing ? u"需要你补充"_s : u"灵犀建议"_s),
                    showMissing ? u"skillSuggestionMissingHeading"_s : u"skillSuggestionUsefulHeading"_s));
                hasHeading = true;
            }

            auto* card = named(new QWidget, u"skillSuggestionCard"_s);
            card->setAttribute(Qt::WA_StyledBackground);
            card->setProperty("missing", showMissing);
            auto* row = new QHBoxLayout(card);
            row->setContentsMargins(12, 8, 12, 8);
            auto* content = new QVBoxLayout;
            content->setSpacing(3);
            auto* category = named(text(heading), u"skillSuggestionKind"_s);
            category->setProperty("missing", showMissing);
            content->addWidget(category);
            const auto id = suggestion.value(u"id"_s).toString();
            const auto suffix = kind + u':' + id;
            auto* summary = named(text(title), u"skillSuggestionTitle:"_s + suffix);
            summary->setProperty("suggestionTitle", true);
            content->addWidget(summary);
            const auto detail = suggestion.value(u"detail"_s).toString();
            if (!detail.isEmpty()) content->addWidget(named(text(detail), u"skillSuggestionDescription"_s));
            row->addLayout(content, 1);

            const bool forField = kind == u"field" || kind == u"fieldReview";
            const auto collection = forField ? u"fields"_s : u"steps"_s;
            if (!id.isEmpty() && findRow(document_, collection, id) >= 0) {
                auto* jump = named(new QPushButton(forField ? u"查看资料"_s : u"查看步骤"_s), u"skillSuggestionJump:"_s + suffix);
                jump->setAccessibleName(u"%1 · %2"_s.arg(jump->text(), title));
                row->addWidget(jump);
                connect(jump, &QPushButton::clicked, this, [this, collection, id, forField, jump] {
                    const auto index = findRow(document_, collection, id);
                    if (index < 0) {
                        jump->setText(forField ? u"资料已移除"_s : u"步骤已移除"_s);
                        jump->setEnabled(false);
                        return;
                    }
                    auto* list = forField ? fields_ : steps_;
                    kinds_->setCurrentWidget(forField ? fieldsPage_ : stepsPage_);
                    list->setCurrentRow(index);
                    list->scrollToItem(list->item(index));
                    list->setFocus();
                });
            }
            suggestionsLayout_->addWidget(card);
        }
    }

    const auto oldIndex = kinds_->indexOf(suggestionsPage_);
    if (!suggestionsLayout_->count()) {
        if (oldIndex >= 0) kinds_->removeTab(oldIndex);
        return;
    }
    if (oldIndex < 0) kinds_->insertTab(0, suggestionsPage_, u"核对建议"_s);
    kinds_->setCurrentWidget(suggestionsPage_);
}

QWidget* SkillEditor::buildSteps() {
    auto* page = new QWidget;
    auto* layout = new QHBoxLayout(page);
    layout->setContentsMargins(8, 10, 8, 8);
    auto* listPanel = new QVBoxLayout;
    steps_ = choices(u"skillSteps"_s, u"操作步骤列表"_s);
    steps_->setMinimumWidth(188);
    listPanel->addWidget(steps_, 1);
    auto* order = new QHBoxLayout;
    moveUp_ = named(new QPushButton(u"上移"_s), u"skillStepUp"_s);
    moveDown_ = named(new QPushButton(u"下移"_s), u"skillStepDown"_s);
    removeStep_ = named(new QPushButton(u"移除"_s), u"skillStepRemove"_s);
    order->addWidget(moveUp_);
    order->addWidget(moveDown_);
    order->addWidget(removeStep_);
    listPanel->addLayout(order);
    layout->addLayout(listPanel, 2);

    stepDetails_ = new QWidget;
    auto* detail = new QVBoxLayout(stepDetails_);
    detail->setContentsMargins(8, 2, 8, 8);
    stepAction_ = named(text(), u"skillStepAction"_s);
    stepTarget_ = text();
    detail->addWidget(stepAction_);
    detail->addWidget(stepTarget_);
    auto* form = new QFormLayout;
    stepName_ = input(u"skillStepName"_s, 256, u"例如：打开入职登记页"_s);
    form->addRow(u"步骤名称"_s, stepName_);
    stepField_ = named(new QComboBox, u"skillStepField"_s);
    stepDataLabel_ = text(u"使用哪项资料"_s);
    stepDataLabel_->setBuddy(stepField_);
    form->addRow(stepDataLabel_, stepField_);
    detail->addLayout(form);

    markSubmit_ = named(new QPushButton, u"skillMarkSubmit"_s);
    detail->addWidget(markSubmit_, 0, Qt::AlignLeft);
    setVerify_ = named(new QPushButton(u"设置结果验证…"_s), u"skillSetVerify"_s);
    detail->addWidget(setVerify_, 0, Qt::AlignLeft);
    verifySummary_ = named(text(), u"skillVerifySummary"_s);
    detail->addWidget(verifySummary_);
    auto* options = new QToolButton;
    options->setText(u"其他规则"_s);
    options->setCheckable(true);
    options->setArrowType(Qt::RightArrow);
    options->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    detail->addWidget(options, 0, Qt::AlignLeft);
    auto* more = new QWidget;
    auto* moreLayout = new QVBoxLayout(more);
    moreLayout->setContentsMargins(12, 0, 0, 0);
    setWhen_ = new QPushButton;
    setRecovery_ = new QPushButton;
    setReview_ = new QPushButton;
    for (auto* button : {setWhen_, setRecovery_, setReview_}) moreLayout->addWidget(button);
    more->hide();
    connect(options, &QToolButton::toggled, more, [options, more](bool open) {
        options->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
        more->setVisible(open);
    });
    detail->addWidget(more);
    detail->addStretch();
    layout->addWidget(scroller(stepDetails_), 3);

    connect(steps_, &QListWidget::currentRowChanged, this, [this] { if (!populating_) showStep(); });
    connect(moveUp_, &QPushButton::clicked, this, [this] { moveStep(-1); });
    connect(moveDown_, &QPushButton::clicked, this, [this] { moveStep(1); });
    connect(removeStep_, &QPushButton::clicked, this, &SkillEditor::removeStep);
    connect(stepName_, &QLineEdit::textChanged, this, [this](const QString& value) {
        updateStep([&](QJsonObject& step) { setText(step, u"label"_s, value); });
    });
    connect(stepField_, &QComboBox::currentIndexChanged, this, [this] {
        updateStep([this](QJsonObject& step) { setText(step, u"field"_s, stepField_->currentData().toString()); });
    });
    connect(markSubmit_, &QPushButton::clicked, this, [this] {
        updateStep([](QJsonObject& step) {
            if (step.value(u"action"_s).toString() == u"submit") {
                step.insert(u"action"_s, step.contains(u"keys"_s) ? u"keys"_s : u"click"_s);
                step.remove(u"submitCandidate"_s);
            } else {
                step.insert(u"action"_s, u"submit"_s);
            }
        }, true);
    });
    connect(setVerify_, &QPushButton::clicked, this, [this] { editRule(u"verify"_s); });
    connect(setWhen_, &QPushButton::clicked, this, [this] { editRule(u"when"_s); });
    connect(setRecovery_, &QPushButton::clicked, this, [this] { editRule(u"onBlocked"_s); });
    connect(setReview_, &QPushButton::clicked, this, [this] { editRule(u"reviewLocator"_s); });
    return page;
}

QWidget* SkillEditor::buildFields() {
    auto* page = new QWidget;
    auto* layout = new QHBoxLayout(page);
    layout->setContentsMargins(8, 10, 8, 8);
    auto* listPanel = new QVBoxLayout;
    fields_ = choices(u"skillFields"_s, u"填写资料列表"_s);
    fields_->setMinimumWidth(185);
    listPanel->addWidget(fields_, 1);
    auto* add = named(new QPushButton(u"添加资料项"_s), u"skillFieldAdd"_s);
    removeField_ = named(new QPushButton(u"移除"_s), u"skillFieldRemove"_s);
    auto* fieldActions = new QHBoxLayout;
    fieldActions->addWidget(add);
    fieldActions->addWidget(removeField_);
    listPanel->addLayout(fieldActions);
    layout->addLayout(listPanel, 2);

    auto* wrapper = new QWidget;
    auto* right = new QVBoxLayout(wrapper);
    right->setContentsMargins(8, 3, 8, 8);
    noFields_ = text(u"这份流程还没有填写资料。可在左侧添加资料项，再选一个填写步骤使用它。"_s);
    right->addWidget(noFields_);
    fieldDetails_ = new QWidget;
    auto* detail = new QVBoxLayout(fieldDetails_);
    detail->setContentsMargins(0, 0, 0, 0);
    detail->addWidget(named(text(u"资料设置"_s), u"skillSectionTitle"_s));
    auto* form = new QFormLayout;
    fieldName_ = input(u"skillFieldName"_s, 120, u"例如：报表月份"_s);
    fieldSource_ = input(u"skillFieldSource"_s, 120, u"留空时按资料名称匹配"_s);
    fieldContext_ = input(u"skillFieldContext"_s, 120, u"例如：区分同名资料的 Excel 工作表"_s);
    fieldType_ = named(new QComboBox, u"skillFieldType"_s);
    for (const auto& [name, type] : {std::pair{u"文字"_s, u"text"_s}, {u"日期"_s, u"date"_s}, {u"整数"_s, u"integer"_s},
            {u"小数或金额"_s, u"decimal"_s}, {u"电子邮箱"_s, u"email"_s}, {u"电话号码"_s, u"phone"_s}, {u"是或否"_s, u"boolean"_s}}) {
        fieldType_->addItem(name, type);
    }
    fieldAliases_ = input(u"skillFieldAliases"_s, 2400, u"用逗号分隔，例如：报到日，入职日期"_s);
    fieldDefault_ = input(u"skillFieldDefault"_s, 4000, u"没有提供时才使用"_s);
    form->setHorizontalSpacing(12);
    form->addRow(u"资料名称"_s, fieldName_);
    form->addRow(u"资料格式"_s, fieldType_);
    form->addRow(u"附件列名或资料标签"_s, fieldSource_);
    form->addRow(u"资料所在分组"_s, fieldContext_);
    form->addRow(u"其他常见名称"_s, fieldAliases_);
    form->addRow(u"默认值"_s, fieldDefault_);
    detail->addLayout(form);
    detail->addWidget(text(u"指令或附件里有本次的值时，优先使用本次提供的值。"_s));
    detail->addStretch();
    right->addWidget(fieldDetails_, 1);
    right->addStretch();
    layout->addWidget(scroller(wrapper), 3);

    connect(fields_, &QListWidget::currentRowChanged, this, [this] { if (!populating_) showField(); });
    connect(add, &QPushButton::clicked, this, &SkillEditor::addField);
    connect(removeField_, &QPushButton::clicked, this, &SkillEditor::removeField);
    connect(fieldName_, &QLineEdit::textChanged, this, [this](const QString& value) {
        updateField([&](QJsonObject& field) { field.insert(u"label"_s, value); });
    });
    for (const auto& [widget, key] : {std::pair{fieldSource_, u"source"_s}, {fieldContext_, u"context"_s}, {fieldDefault_, u"default"_s}}) {
        connect(widget, &QLineEdit::textChanged, this, [this, key](const QString& value) {
            updateField([&](QJsonObject& field) { setText(field, key, value); });
        });
    }
    connect(fieldType_, &QComboBox::currentIndexChanged, this, [this] {
        updateField([this](QJsonObject& field) { field.insert(u"type"_s, fieldType_->currentData().toString()); });
    });
    connect(fieldAliases_, &QLineEdit::textChanged, this, [this](const QString& value) {
        updateField([&](QJsonObject& field) {
            QJsonArray names;
            for (const auto& part : value.split(QRegularExpression(u"[,，;；]"_s))) {
                if (!part.trimmed().isEmpty()) names.append(part.trimmed());
            }
            if (names.isEmpty()) field.remove(u"aliases"_s);
            else field.insert(u"aliases"_s, names);
        });
    });
    return page;
}

void SkillEditor::setDocument(const QJsonObject& document, int version) {
    const QScopedValueRollback guard(populating_, true);
    const bool same = !document_.isEmpty() && document_ == document;
    setSuggestions({});
    document_ = document;
    empty_->setVisible(document_.isEmpty());
    body_->setVisible(!document_.isEmpty());
    name_->setText(document_.value(u"name"_s).toString());
    description_->setText(document_.value(u"description"_s).toString());
    revision_->setText(version > 0 ? u"第 %1 版"_s.arg(version) : u"录制草稿"_s);
    if (!same) kinds_->setCurrentWidget(stepsPage_);
    refreshLists(same ? steps_->currentRow() : 0, same ? fields_->currentRow() : 0);
}

void SkillEditor::refreshLists(int step, int field) {
    const QScopedValueRollback guard(populating_, true);
    const auto steps = document_.value(u"steps"_s).toArray();
    steps_->clear();
    for (int i = 0; i < steps.size(); ++i) steps_->addItem(stepTitle(document_, steps.at(i).toObject(), i));
    const auto fields = document_.value(u"fields"_s).toArray();
    fields_->clear();
    for (const auto& item : fields) fields_->addItem(item.toObject().value(u"label"_s).toString());
    steps_->setCurrentRow(steps.isEmpty() ? -1 : std::clamp(step, 0, static_cast<int>(steps.size()) - 1));
    fields_->setCurrentRow(fields.isEmpty() ? -1 : std::clamp(field, 0, static_cast<int>(fields.size()) - 1));
    showStep();
    showField();
}

void SkillEditor::showStep() {
    const QScopedValueRollback guard(populating_, true);
    const auto index = steps_->currentRow();
    stepDetails_->setEnabled(index >= 0);
    const auto steps = document_.value(u"steps"_s).toArray();
    moveUp_->setEnabled(index > 0);
    moveDown_->setEnabled(index >= 0 && index + 1 < steps.size());
    removeStep_->setEnabled(index >= 0 && steps.size() > 1);
    if (index < 0) return;
    const auto step = steps.at(index).toObject();
    const auto action = step.value(u"action"_s).toString();
    const auto submitted = action == u"submit";
    stepAction_->setText(actionName(action));
    stepTarget_->setText(targetName(document_, step));
    stepName_->setText(step.value(u"label"_s).toString().startsWith(u"Edit #") ? QString{} : step.value(u"label"_s).toString());
    const bool bindsField = action == u"fill" || action == u"paste";
    stepField_->setVisible(bindsField);
    stepDataLabel_->setVisible(bindsField);
    if (bindsField) fillChoices(stepField_, document_.value(u"fields"_s).toArray(), step.value(u"field"_s).toString(),
        action == u"paste" ? u"使用之前复制的内容"_s : QString{});
    markSubmit_->setVisible(action == u"click" || action == u"keys" || submitted);
    const bool fixedApproval = submitted && requiresApproval(step);
    markSubmit_->setText(fixedApproval ? u"提交前需要确认"_s : submitted ? u"改为普通操作"_s : u"提交前请我确认"_s);
    markSubmit_->setEnabled(!fixedApproval);
    markSubmit_->setToolTip(fixedApproval ? u"这是提交控件或按窗口位置执行的点击，运行时需要人工确认。"_s : QString{});
    const auto verify = step.value(u"verify"_s).toObject();
    verifySummary_->setText(verify.isEmpty() ? (submitted ? u"保存前，请设置如何确认提交成功。"_s : u"可设置一个结果条件，供灵犀完成后核对。"_s)
                                            : statusForRule(verify, document_));
    setWhen_->setText(step.contains(u"when"_s) ? u"修改执行条件…"_s : u"设置执行条件…"_s);
    setRecovery_->setText(step.contains(u"onBlocked"_s) ? u"修改异常处理…"_s : u"设置异常处理…"_s);
    setReview_->setVisible(bindsField);
    setReview_->setText(step.contains(u"reviewLocator"_s) ? u"修改核对位置…"_s : u"设置核对位置…"_s);
}

void SkillEditor::showField() {
    const QScopedValueRollback guard(populating_, true);
    const auto row = fields_->currentRow();
    fieldDetails_->setVisible(row >= 0);
    noFields_->setVisible(row < 0);
    removeField_->setEnabled(row >= 0);
    if (row < 0) return;
    const auto field = document_.value(u"fields"_s).toArray().at(row).toObject();
    fieldName_->setText(field.value(u"label"_s).toString());
    fieldType_->setCurrentIndex(std::max(0, fieldType_->findData(field.value(u"type"_s).toString(u"text"_s))));
    fieldSource_->setText(field.value(u"source"_s).toString());
    fieldContext_->setText(field.value(u"context"_s).toString());
    fieldDefault_->setText(field.value(u"default"_s).toString());
    QStringList aliases;
    for (const auto& item : field.value(u"aliases"_s).toArray()) aliases.append(item.toString());
    fieldAliases_->setText(aliases.join(u"，"_s));
}

void SkillEditor::refreshStepTitles() {
    const auto steps = document_.value(u"steps"_s).toArray();
    for (int i = 0; i < steps_->count(); ++i) steps_->item(i)->setText(stepTitle(document_, steps.at(i).toObject(), i));
}

void SkillEditor::updateStep(const std::function<void(QJsonObject&)>& edit, bool refresh) {
    if (populating_ || steps_->currentRow() < 0) return;
    auto steps = document_.value(u"steps"_s).toArray();
    const auto index = steps_->currentRow();
    auto step = steps.at(index).toObject();
    edit(step);
    steps[index] = step;
    document_.insert(u"steps"_s, steps);
    refreshStepTitles();
    if (refresh) showStep();
    changed_();
}

void SkillEditor::updateField(const std::function<void(QJsonObject&)>& edit) {
    if (populating_ || fields_->currentRow() < 0) return;
    auto fields = document_.value(u"fields"_s).toArray();
    const auto row = fields_->currentRow();
    auto field = fields.at(row).toObject();
    edit(field);
    fields[row] = field;
    document_.insert(u"fields"_s, fields);
    fields_->item(row)->setText(field.value(u"label"_s).toString());
    refreshStepTitles();
    showStep();
    changed_();
}

void SkillEditor::moveStep(int offset) {
    auto steps = document_.value(u"steps"_s).toArray();
    const int from = steps_->currentRow();
    const int to = from + offset;
    if (from < 0 || to < 0 || to >= steps.size()) return;
    const auto step = steps.takeAt(from);
    steps.insert(to, step);
    document_.insert(u"steps"_s, steps);
    refreshLists(to, fields_->currentRow());
    changed_();
}

void SkillEditor::removeStep() {
    auto steps = document_.value(u"steps"_s).toArray();
    const auto index = steps_->currentRow();
    if (index < 0 || steps.size() <= 1) return;
    const auto id = steps.at(index).toObject().value(u"id"_s);
    for (const auto& item : steps) {
        if (item.toObject().value(u"onBlocked"_s).toObject().value(u"goto"_s) == id) {
            QMessageBox::information(this, u"步骤仍在使用"_s, u"有其他步骤的异常处理会转到这里。请先修改那条规则。"_s);
            return;
        }
    }
    steps.removeAt(index);
    document_.insert(u"steps"_s, steps);
    refreshLists(index, fields_->currentRow());
    changed_();
}

void SkillEditor::addField() {
    auto fields = document_.value(u"fields"_s).toArray();
    if (fields.size() >= 200) return;
    fields.append(QJsonObject{{u"id"_s, u"field-"_s + QUuid::createUuid().toString(QUuid::WithoutBraces)},
                              {u"type"_s, u"text"_s}, {u"label"_s, u"新资料项"_s}});
    document_.insert(u"fields"_s, fields);
    refreshLists(steps_->currentRow(), static_cast<int>(fields.size()) - 1);
    fieldName_->setFocus();
    fieldName_->selectAll();
    changed_();
}

void SkillEditor::removeField() {
    auto fields = document_.value(u"fields"_s).toArray();
    const auto row = fields_->currentRow();
    if (row < 0) return;
    const auto id = fields.at(row).toObject().value(u"id"_s);
    for (const auto& item : document_.value(u"steps"_s).toArray()) {
        const auto step = item.toObject();
        if (step.value(u"field"_s) == id || step.value(u"verify"_s).toObject().value(u"field"_s) == id ||
            step.value(u"when"_s).toObject().value(u"field"_s) == id ||
            step.value(u"onBlocked"_s).toObject().value(u"when"_s).toObject().value(u"field"_s) == id) {
            QMessageBox::information(this, u"资料项仍在使用"_s, u"请先把使用这项资料的填写步骤或规则改为其他资料。"_s);
            return;
        }
    }
    fields.removeAt(row);
    document_.insert(u"fields"_s, fields);
    refreshLists(steps_->currentRow(), row);
    changed_();
}

QString SkillEditor::validationMessage() const {
    if (document_.isEmpty()) return {};
    if (document_.value(u"name"_s).toString().trimmed().isEmpty()) return u"请输入流程名称。"_s;
    for (const auto& item : document_.value(u"fields"_s).toArray()) {
        const auto field = item.toObject();
        if (field.value(u"label"_s).toString().trimmed().isEmpty()) return u"请为每项填写资料命名。"_s;
        const auto aliases = field.value(u"aliases"_s).toArray();
        if (aliases.size() > 20 || std::ranges::any_of(aliases, [](const QJsonValue& alias) { return alias.toString().size() > 120; })) {
            return u"资料别名最多填写 20 个，每个最多 120 个字符。"_s;
        }
    }
    const auto steps = document_.value(u"steps"_s).toArray();
    if (steps.isEmpty()) return u"流程需要至少一个录制步骤。"_s;
    for (int i = 0; i < steps.size(); ++i) {
        const auto step = steps.at(i).toObject();
        if (step.value(u"action"_s).toString() == u"submit" && step.value(u"verify"_s).toObject().isEmpty()) {
            return u"请为第 %1 步设置结果验证。"_s.arg(i + 1);
        }
        if (step.value(u"action"_s).toString() == u"click" && requiresApproval(step)) {
            return u"请为第 %1 步开启提交前确认。"_s.arg(i + 1);
        }
        if (step.value(u"action"_s).toString() == u"fill" && step.value(u"field"_s).toString().isEmpty()) {
            return u"请为第 %1 步选择要填写的资料。"_s.arg(i + 1);
        }
    }
    return {};
}

void SkillEditor::setEditingEnabled(bool enabled) {
    body_->setEnabled(enabled);
}

void SkillEditor::editRule(const QString& key) {
    enum Match { exactText, containsText, exactField, containsField, wholeField };
    const auto index = steps_->currentRow();
    if (index < 0) return;
    const auto steps = document_.value(u"steps"_s).toArray();
    const auto step = steps.at(index).toObject();
    const auto target = step.value(u"target"_s).toString();
    const bool review = key == u"reviewLocator";
    const bool recovery = key == u"onBlocked";
    const auto stored = step.value(key).toObject();
    QJsonObject current = recovery ? stored.value(u"when"_s).toObject() : stored;
    if (review) current = {{u"locator"_s, step.value(u"reviewLocator"_s)}, {u"target"_s, step.value(u"reviewTarget"_s)}};
    QDialog dialog(this);
    dialog.setObjectName(u"skillConditionDialog"_s);
    dialog.setWindowTitle(review ? u"设置核对位置"_s : recovery ? u"设置异常处理"_s : key == u"when" ? u"设置执行条件"_s : u"设置结果验证"_s);
    dialog.setMinimumWidth(415);
    auto* layout = new QVBoxLayout(&dialog);
    if (key == u"verify" && step.value(u"action"_s).toString() == u"submit") {
        layout->addWidget(text(u"选一个提交前后都能查看的位置。灵犀会用它查重，并核对提交结果。"_s));
    }
    auto* form = new QFormLayout;
    auto* controls = named(new QComboBox, u"skillConditionControl"_s);
    appendControl(controls, u"当前使用的位置"_s, current.value(u"locator"_s), current.value(u"target"_s).toString(target));
    appendControl(controls, u"演示中观察到的结果位置"_s, step.value(u"suggestedVerifyLocator"_s), target);
    for (int i = 0; i < steps.size(); ++i) {
        const auto candidate = steps.at(i).toObject();
        appendControl(controls, stepTitle(document_, candidate, i), candidate.value(u"locator"_s), candidate.value(u"target"_s).toString());
    }
    controls->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    controls->setMinimumContentsLength(23);
    form->addRow(review ? u"从哪里读回实际值"_s : u"要检查的位置"_s, controls);
    if (!review && !step.contains(u"suggestedVerifyLocator"_s)) {
        form->addRow(text(u"如果列表里没有结果位置，可以在录制时点一下显示结果的地方。"_s));
    }
    auto* match = named(new QComboBox, u"skillConditionMatch"_s);
    match->addItems({u"等于固定文字"_s, u"包含固定文字"_s, u"等于本次资料值"_s, u"包含本次资料值"_s, u"包含完整资料值"_s});
    const bool byField = current.contains(u"field"_s);
    const bool includes = current.value(u"contains"_s).toBool();
    match->setCurrentIndex(byField && current.value(u"wholeValue"_s).toBool() ? wholeField :
        byField ? (includes ? containsField : exactField) : (includes ? containsText : exactText));
    auto* expected = input(u"skillConditionText"_s, 4000, u"例如：保存成功"_s);
    expected->setText(current.value(u"equals"_s).toString());
    auto* field = named(new QComboBox, u"skillConditionField"_s);
    fillChoices(field, document_.value(u"fields"_s).toArray(), current.value(u"field"_s).toString(), u"选择一项资料"_s);
    auto* expectedLabel = text(u"结果文字"_s);
    auto* fieldLabel = text(u"本次资料"_s);
    auto* matchLabel = text(u"怎样算匹配"_s);
    auto* selectionLabel = text(u"要检查的状态"_s);
    auto* selection = named(new QComboBox(&dialog), u"skillConditionSelection"_s);
    selection->addItem(u"已选中"_s, u"selected"_s);
    selection->addItem(u"未选中"_s, u"unselected"_s);
    selection->setCurrentIndex(current.value(u"equals"_s).toString() == u"unselected" ? 1 : 0);
    if (!review) {
        form->addRow(matchLabel, match);
        form->addRow(expectedLabel, expected);
        form->addRow(fieldLabel, field);
        form->addRow(selectionLabel, selection);
    } else {
        match->hide(); expected->hide(); field->hide(); expectedLabel->hide(); fieldLabel->hide();
        matchLabel->hide(); selectionLabel->hide(); selection->hide();
        match->setParent(&dialog); expected->setParent(&dialog); field->setParent(&dialog);
        expectedLabel->setParent(&dialog); fieldLabel->setParent(&dialog);
        matchLabel->setParent(&dialog); selectionLabel->setParent(&dialog);
    }
    auto* jump = named(new QComboBox(&dialog), u"skillConditionJump"_s);
    jump->addItem(u"选择要转到的步骤"_s, QString{});
    for (int i = 0; i < steps.size(); ++i) {
        if (i == index) continue;
        const auto candidate = steps.at(i).toObject();
        jump->addItem(stepTitle(document_, candidate, i), candidate.value(u"id"_s).toString());
    }
    jump->setCurrentIndex(std::max(0, jump->findData(stored.value(u"goto"_s).toString())));
    if (recovery) form->addRow(u"符合条件时转到"_s, jump);
    else jump->hide();
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(u"应用设置"_s);
    buttons->button(QDialogButtonBox::Cancel)->setText(u"取消"_s);
    if (!current.value(u"locator"_s).isUndefined() && (!review || step.contains(u"reviewLocator"_s))) {
        auto* clear = buttons->addButton(u"移除此设置"_s, QDialogButtonBox::DestructiveRole);
        connect(clear, &QPushButton::clicked, &dialog, [&dialog] { dialog.done(2); });
    }
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    const auto readsSelection = [controls] {
        return controls->currentData().toJsonObject().value(u"locator"_s).toObject()
            .value(u"readMode"_s).toString() == u"selectionState";
    };
    const auto update = [&] {
        const bool fieldMatch = match->currentIndex() >= exactField;
        const bool stateMatch = readsSelection();
        match->setVisible(!review && !stateMatch);
        matchLabel->setVisible(!review && !stateMatch);
        expected->setVisible(!review && !stateMatch && !fieldMatch);
        expectedLabel->setVisible(!review && !stateMatch && !fieldMatch);
        field->setVisible(!review && !stateMatch && fieldMatch);
        fieldLabel->setVisible(!review && !stateMatch && fieldMatch);
        selection->setVisible(!review && stateMatch);
        selectionLabel->setVisible(!review && stateMatch);
        buttons->button(QDialogButtonBox::Ok)->setEnabled(controls->count() &&
            (review || stateMatch || (fieldMatch ? !field->currentData().toString().isEmpty() : !expected->text().trimmed().isEmpty())) &&
            (!recovery || !jump->currentData().toString().isEmpty()));
    };
    connect(controls, &QComboBox::currentIndexChanged, &dialog, update);
    connect(match, &QComboBox::currentIndexChanged, &dialog, update);
    connect(field, &QComboBox::currentIndexChanged, &dialog, update);
    connect(jump, &QComboBox::currentIndexChanged, &dialog, update);
    connect(expected, &QLineEdit::textChanged, &dialog, update);
    update();
    layout->activate();
    dialog.resize(dialog.sizeHint().expandedTo(QSize(460, 0)));
    const auto result = dialog.exec();
    if (result == QDialog::Rejected) return;
    updateStep([&](QJsonObject& item) {
        if (result == 2) {
            item.remove(key);
            if (review) item.remove(u"reviewTarget"_s);
            return;
        }
        auto condition = controls->currentData().toJsonObject();
        const auto sourceTarget = condition.value(u"target"_s).toString();
        if (sourceTarget == target) condition.remove(u"target"_s);
        if (review) {
            item.insert(key, condition.value(u"locator"_s));
            if (sourceTarget == target) item.remove(u"reviewTarget"_s);
            else item.insert(u"reviewTarget"_s, sourceTarget);
        } else {
            const auto mode = match->currentIndex();
            if (readsSelection()) {
                const auto state = selection->currentData().toString();
                condition.insert(u"equals"_s, state);
                if (key == u"verify") {
                    const auto scoped = [target](QJsonObject rule) {
                        if (rule.value(u"target"_s).toString(target) == target) rule.remove(u"target"_s);
                        return rule;
                    };
                    auto previous = scoped(current);
                    const auto previousState = previous.take(u"equals"_s).toString();
                    auto chosen = condition;
                    chosen.remove(u"equals"_s);
                    if (previous == chosen && (previousState == u"selected" || previousState == u"unselected")) {
                        previous.insert(u"equals"_s, previousState == u"selected" ? u"unselected"_s : u"selected"_s);
                        if (scoped(item.value(u"when"_s).toObject()) == previous) {
                            previous.insert(u"equals"_s, state == u"selected" ? u"unselected"_s : u"selected"_s);
                            item.insert(u"when"_s, previous);
                        }
                    }
                }
            }
            else {
                if (mode >= exactField) condition.insert(u"field"_s, field->currentData().toString());
                else condition.insert(u"equals"_s, expected->text());
                if (mode == containsText || mode == containsField || mode == wholeField) condition.insert(u"contains"_s, true);
                if (mode == wholeField) condition.insert(u"wholeValue"_s, true);
            }
            if (recovery) item.insert(key, QJsonObject{{u"when"_s, condition}, {u"goto"_s, jump->currentData().toString()}});
            else item.insert(key, condition);
        }
    }, true);
}

} // namespace lingxi
