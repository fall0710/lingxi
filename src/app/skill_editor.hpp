#pragma once

#include <QJsonObject>
#include <QWidget>

#include <functional>

class QComboBox;
class QJsonArray;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTabWidget;
class QVBoxLayout;

namespace lingxi {

class SkillEditor final : public QWidget {
public:
    explicit SkillEditor(std::function<void()> changed, std::function<void()> recordNew, QWidget* parent = nullptr);

    void setDocument(const QJsonObject& document, int version = 0);
    void setSuggestions(const QJsonArray& suggestions);
    const QJsonObject& document() const { return document_; }
    QString validationMessage() const;
    void setEditingEnabled(bool enabled);

private:
    QWidget* buildSteps();
    QWidget* buildFields();
    QWidget* buildSuggestions();
    void refreshLists(int step = -1, int field = -1);
    void showStep();
    void showField();
    void updateStep(const std::function<void(QJsonObject&)>& edit, bool refresh = false);
    void updateField(const std::function<void(QJsonObject&)>& edit);
    void moveStep(int offset);
    void removeStep();
    void addField();
    void removeField();
    void editRule(const QString& key);
    void refreshStepTitles();

    QJsonObject document_;
    std::function<void()> changed_;
    bool populating_{};
    QWidget* empty_{};
    QWidget* body_{};
    QLineEdit* name_{};
    QLineEdit* description_{};
    QLabel* revision_{};
    QTabWidget* kinds_{};
    QWidget* stepsPage_{};
    QWidget* fieldsPage_{};
    QWidget* suggestionsPage_{};
    QVBoxLayout* suggestionsLayout_{};
    QListWidget* steps_{};
    QWidget* stepDetails_{};
    QLineEdit* stepName_{};
    QLabel* stepAction_{};
    QLabel* stepTarget_{};
    QLabel* stepDataLabel_{};
    QComboBox* stepField_{};
    QPushButton* moveUp_{};
    QPushButton* moveDown_{};
    QPushButton* removeStep_{};
    QPushButton* markSubmit_{};
    QPushButton* setVerify_{};
    QLabel* verifySummary_{};
    QPushButton* setWhen_{};
    QPushButton* setRecovery_{};
    QPushButton* setReview_{};
    QListWidget* fields_{};
    QWidget* fieldDetails_{};
    QLabel* noFields_{};
    QLineEdit* fieldName_{};
    QLineEdit* fieldSource_{};
    QLineEdit* fieldContext_{};
    QLineEdit* fieldDefault_{};
    QLineEdit* fieldAliases_{};
    QComboBox* fieldType_{};
    QPushButton* removeField_{};
};

} // namespace lingxi
