#pragma once

#include <QApplication>
#include <QString>

namespace falcon::desktop::sandbox {
int capture_speed_float(QApplication& app, const QString& out_dir);
int capture_file_preview(QApplication& app, const QString& out_dir);
} // namespace falcon::desktop::sandbox
