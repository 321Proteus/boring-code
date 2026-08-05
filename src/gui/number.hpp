#pragma once

#include <QLabel>

using IntWidth = uint8_t;

class NumberLabel : public QLabel {
    Q_OBJECT

public:
    explicit NumberLabel(quint64 value, int number, IntWidth width = 0, QWidget *parent = nullptr)
        : QLabel(parent), m_value(value), width(width) {
            setText(decimalText());
        }

protected:
    void enterEvent(QEnterEvent* event) override {
        setText(hexText());
        QLabel::enterEvent(event);
    }
    void leaveEvent(QEvent* event) override {
        setText(decimalText());
        QLabel::leaveEvent(event);
    }

private:
    quint64 m_value;
    IntWidth width;

    // 0 width means no padding
    int hexDigits() const { return width ? width / 4 : 0; }

    QString decimalText() const { return QString::number(m_value); }

    QString hexText() const {
        QString hex = QString::number(quint64(m_value), 16).toUpper();
        if (int digits = hexDigits(); digits > 0)
            hex = hex.rightJustified(digits, '0');
        return "0x" + hex;
    }

};