//! Fcitx5 addon 的分类日志；分类在 qingjian.cpp 定义，其他翻译单元声明。
#pragma once
#include <fcitx-utils/log.h>

FCITX_DECLARE_LOG_CATEGORY(qingjianLog);

#define QINGJIAN_DEBUG() FCITX_LOGC(qingjianLog, Debug)
#define QINGJIAN_INFO()  FCITX_LOGC(qingjianLog, Info)
#define QINGJIAN_WARN()  FCITX_LOGC(qingjianLog, Warn)
#define QINGJIAN_ERROR() FCITX_LOGC(qingjianLog, Error)
