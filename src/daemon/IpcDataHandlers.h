#pragma once
// daemon IPC 数据面入口（实现在 IpcDataHandlers.cpp）
#include "ipc/IpcProtocol.h"
#include <functional>
#include <string>

namespace hl {
namespace daemonipc {

// 监控暂停状态变化回调（托盘图标同步用）：IPC 会话线程修改暂停状态后，
// 通过它把结果投递给 daemon 主线程更新托盘图标。由 DaemonMain 装配时注册。
void setMonitoringPausedCallback(std::function<void(bool paused)> cb);

// 数据面请求分发（设备/规则/程序/监控/设置/日志/配置）。
// 返回 false 表示消息不属于数据面（由调用方继续处理或回 unknown）。
bool handleDataRequest(const ipc::Message& req, ipc::Message& resp);

// 应用场景：启用场景内规则、禁用其余，并同步引擎重新求值（IPC 与托盘菜单共用）。
bool applyScene(const std::wstring& id, std::wstring& err);

// 事件推送桥：设备变化 / 规则状态 / 新日志 -> IpcServer::broadcast。
// 在 daemon 装配完成后调用一次（回调是单槽）。
void installEventBridges();

} // namespace daemonipc
} // namespace hl
