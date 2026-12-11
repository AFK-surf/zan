# #237 的 0.4.5 宿主输入

在此目录运行 `python3 generate.py --out replay.csv`。需要 C++20，使用 `CXX` 或系统 `c++`；无需网络或 Zan 工作树。程序编译完整回放源，重建 CSV，并逐字节核对随包提供的原始 `expected.csv`。该文件可直接喂给 B1，历史宿主不发任何新增的几何或模式字段。

宿主源基线为 86afb5aab4be90c344caad65cb277a3260aa2c59，Chromium 160.0.8195.19。frames.cc 是原评审使用的独立事件序列与仓内 C++ Mock host，包含父布局和子窗尺寸计算的生产片段。UI 参考为已合入的 #237。这里没有实际窗口系统。

每行代表一个布局采样。分组键为 motion_profile（展开时长 300/400 ms）、hz（60/240）和 rtl（0/1）；frame 是组内序号。stage 0 隐藏，1 悬浮展开，2 中途收起，3 反向再展开，4 钉住，5 缩窗并收起，6 放宽并反向展开，7 改固定宽，8 收至隐藏。region、child 为 DIP，visible=0 时 child 不代表可见几何。flyout、collapsed 是原生回放观察量。向 Pion 提交 sidebarWidth=snapshot_width，并以 child 设置可见表面宽；只用 expected_inset 做断言，切勿把 flyout 或 expected_inset 注入被测 UI。新旧 UI 在相同帧的选中行左右位置应相同。

Run `python3 replay.py` from a checkout with the pinned Pion toolchain and Invar dependency. This also checks the painted selected row on every visible legacy frame.
