#pragma once

#include <QLabel>

using IntWidth = uint8_t;

/* Shows one text normally and another one while hovered */
class HoverLabel : public QLabel {
public:
    HoverLabel(const QString& normal, const QString& hovered, QWidget* parent = nullptr)
        : QLabel(parent), normal(normal), hovered(hovered) {
            setTextFormat(Qt::PlainText); // the text can come from the traced process
            setText(normal);
        }

protected:
    void enterEvent(QEnterEvent* event) override {
        // Never shrink under the cursor, or the label would flicker between the two texts
        setMinimumWidth(width());
        setText(hovered);
        QLabel::enterEvent(event);
    }
    void leaveEvent(QEvent* event) override {
        setMinimumWidth(0);
        setText(normal);
        QLabel::leaveEvent(event);
    }

private:
    QString normal;
    QString hovered;

};

/* A number shown in decimal with hex on hover, or the other way around if hex_first */
class NumberLabel : public HoverLabel {
    Q_OBJECT

public:
    explicit NumberLabel(quint64 value, int number, IntWidth width = 0, QWidget *parent = nullptr,
        bool hex_first = false)
        : HoverLabel(
            hex_first ? hexText(value, width) : QString::number(value),
            hex_first ? QString::number(value) : hexText(value, width),
            parent) {}

private:
    // 0 width means no padding
    static QString hexText(quint64 value, IntWidth width) {
        QString hex = QString::number(value, 16).toUpper();
        if (width) hex = hex.rightJustified(width / 4, '0');
        return "0x" + hex;
    }

};