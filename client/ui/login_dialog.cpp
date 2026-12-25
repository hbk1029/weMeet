#include "login_dialog.h"
#include "ui_login_dialog.h"
#include <QMessageBox>
#include <QStyle>
#include <QDebug>

namespace {
// 默认填入的本地联调测试账号（test1）
constexpr const char* kDefaultTestTel  = "13800000001";
constexpr const char* kDefaultTestPass = "Test1234";
}  // namespace

LoginDialog::LoginDialog(QWidget *parent)
    : QDialog(parent), ui(new Ui::LoginDialog), m_isLoginMode(true)
{
    ui->setupUi(this);

    QFont titleFont = ui->lb_title->font();
    titleFont.setLetterSpacing(QFont::AbsoluteSpacing, 1.2);
    ui->lb_title->setFont(titleFont);

    QFont subFont = ui->lb_subtitle->font();
    subFont.setLetterSpacing(QFont::AbsoluteSpacing, 0.5);
    ui->lb_subtitle->setFont(subFont);

    ui->le_tel->setText(QString::fromLatin1(kDefaultTestTel));
    ui->le_password->setText(QString::fromLatin1(kDefaultTestPass));

    setTabButtonStyle(ui->pb_login, true);
    setTabButtonStyle(ui->pb_register, false);
    ui->pb_login->setAutoDefault(false);
    ui->pb_register->setAutoDefault(false);
    ui->pb_submit->setDefault(true);

    connect(ui->le_tel, &QLineEdit::returnPressed, this, &LoginDialog::on_pb_submit_clicked);
    connect(ui->le_password, &QLineEdit::returnPressed, this, &LoginDialog::on_pb_submit_clicked);
    connect(ui->le_passwordAgain, &QLineEdit::returnPressed, this, &LoginDialog::on_pb_submit_clicked);
}

LoginDialog::~LoginDialog()
{
    delete ui;
}

void LoginDialog::setTabButtonStyle(QPushButton* button, bool active)
{
    button->setProperty("active", active ? "true" : "false");
    button->style()->unpolish(button);
    button->style()->polish(button);
}

void LoginDialog::on_pb_login_clicked()
{
    m_isLoginMode = true;
    ui->le_name->setVisible(false);
    ui->le_passwordAgain->setVisible(false);
    if (ui->le_tel->text().isEmpty() && ui->le_password->text().isEmpty()) {
        ui->le_tel->setText(QString::fromLatin1(kDefaultTestTel));
        ui->le_password->setText(QString::fromLatin1(kDefaultTestPass));
    }
    ui->pb_submit->setText(QString::fromUtf8("登录"));
    setTabButtonStyle(ui->pb_login, true);
    setTabButtonStyle(ui->pb_register, false);
    ui->pb_login->setAutoDefault(false);
    ui->pb_register->setAutoDefault(false);
    ui->pb_submit->setDefault(true);
}

void LoginDialog::on_pb_register_clicked()
{
    m_isLoginMode = false;
    ui->le_name->clear();
    ui->le_tel->clear();
    ui->le_password->clear();
    ui->le_passwordAgain->clear();
    ui->le_name->setVisible(true);
    ui->le_passwordAgain->setVisible(true);
    ui->pb_submit->setText(QString::fromUtf8("注册"));
    setTabButtonStyle(ui->pb_login, false);
    setTabButtonStyle(ui->pb_register, true);
}

void LoginDialog::on_pb_submit_clicked()
{
    qDebug() << "on_pb_submit_clicked called, loginMode:" << m_isLoginMode;
    QString tel = ui->le_tel->text().trimmed();
    QString pass = ui->le_password->text().trimmed();
    QString telTmp = tel;
    QString passTmp = pass;

    qDebug() << "tel:" << tel << "pass len:" << pass.length();
    if (tel.isEmpty() || telTmp.remove(" ").isEmpty()) {
        QMessageBox::warning(this, QString::fromUtf8("提示"), QString::fromUtf8("输入电话号为空或全空格"));
        return;
    }
    if (pass.isEmpty() || passTmp.remove(" ").isEmpty()) {
        QMessageBox::warning(this, QString::fromUtf8("提示"), QString::fromUtf8("输入密码为空或全空格"));
        return;
    }
    if (tel.length() != 11) {
        QMessageBox::warning(this, QString::fromUtf8("提示"), QString::fromUtf8("电话号必须为11位"));
        return;
    }
    if (pass.length() < 8 || pass.length() > 16) {
        QMessageBox::warning(this, QString::fromUtf8("提示"), QString::fromUtf8("密码必须为8-16位"));
        return;
    }

    if (m_isLoginMode) {
        Q_EMIT sig_loginData(tel, pass);
    } else {
        QString name = ui->le_name->text().trimmed();
        QString nameTmp = name;
        if (name.isEmpty() || nameTmp.remove(" ").isEmpty()) {
            QMessageBox::warning(this, QString::fromUtf8("提示"), QString::fromUtf8("输入昵称为空或全空格"));
            return;
        }
        QString passAgain = ui->le_passwordAgain->text();
        if (pass != passAgain) {
            QMessageBox::warning(this, QString::fromUtf8("提示"), QString::fromUtf8("两次输入密码必须一致"));
            return;
        }
        bool hasUpper = false, hasLower = false, hasDigit = false;
        for (const QChar& c : pass) {
            if (c.isUpper()) hasUpper = true;
            else if (c.isLower()) hasLower = true;
            else if (c.isDigit()) hasDigit = true;
        }
        if (!hasUpper || !hasLower || !hasDigit) {
            QMessageBox::warning(this, QString::fromUtf8("提示"), QString::fromUtf8("密码需包含大写字母、小写字母和数字"));
            return;
        }
        Q_EMIT sig_registerData(name, tel, pass);
    }
}

void LoginDialog::setLoginInfo(const QString& tel, const QString& pass)
{
    ui->le_tel->setText(tel);
    ui->le_password->setText(pass);
}

QString LoginDialog::getPass() const
{
    return ui->le_password->text().trimmed();
}

void LoginDialog::closeEvent(QCloseEvent *event)
{
    qDebug() << __func__;
    event->accept();
    Q_EMIT sig_closeProcess();
}
