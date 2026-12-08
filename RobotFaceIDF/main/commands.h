// commands.h - 本機指令編號（語音辨識 sr.h 與狀態機 robot.h 共用）
#pragma once

enum {
  // MultiNet 的本機指令
  CMD_HAPPY, CMD_ANGRY, CMD_SLEEP, CMD_WAKEUP, CMD_LOUD, CMD_SOFT, CMD_QUIET, CMD_TIME,
  CMD_TIMER1, CMD_TIMER3, CMD_TIMER5, CMD_TIMER_STOP,
  CMD_NUM,
  // 內部情境（不是語音指令）
  CMD_CONFUSED = CMD_NUM, CMD_REJOICE, CMD_TIMER_DONE,
  CMD_ALL
};

static const char *const kCmdName[] = {"開心一點", "生氣", "睡覺", "起床", "大聲一點", "小聲一點", "安靜", "現在幾點",
                                       "計時一分鐘", "計時三分鐘", "計時五分鐘", "取消計時",
                                       "聽不懂", "網路恢復", "計時到了"};
static_assert(sizeof(kCmdName) / sizeof(kCmdName[0]) == CMD_ALL, "kCmdName 與指令編號數量不符");
