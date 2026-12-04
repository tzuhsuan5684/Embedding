// commands.h - 本機指令編號（語音辨識 sr.h 與狀態機 robot.h 共用）
#pragma once

enum {
  // MultiNet 的 8 個本機指令
  CMD_HAPPY, CMD_ANGRY, CMD_SLEEP, CMD_WAKEUP, CMD_LOUD, CMD_SOFT, CMD_QUIET, CMD_TIME,
  CMD_NUM,
  // 內部情境（不是語音指令）
  CMD_CONFUSED = CMD_NUM, CMD_REJOICE,
  CMD_ALL
};

static const char *const kCmdName[] = {"開心一點", "生氣", "睡覺", "起床", "大聲一點", "小聲一點", "安靜", "現在幾點",
                                       "聽不懂", "網路恢復"};
static_assert(sizeof(kCmdName) / sizeof(kCmdName[0]) == CMD_ALL, "kCmdName 與指令編號數量不符");
