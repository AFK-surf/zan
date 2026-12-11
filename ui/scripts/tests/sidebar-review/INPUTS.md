# 输入与历史反例

| 输入 | 结构 / 单位 | 如何核对 |
|---|---|---|
| cases.json / allocation | user、window、leading、trailing（DIP），organizer、panel（0/1）；取各数组笛卡尔积 | 编译冷打后的 CalculateHorizontalLayout。两版比较实分宽；支持 fully_expanded 的版本另算同帧目标并与真实展开分支比较。原版无此入口时使用实分宽作为参照。 |
| cases.json / motion | 每项为 [展开时长 300/400 ms，Hz，区域可分配上限 DIP，保存的用户宽 DIP] | 两版同事件先展开悬浮，钉住，完全收起和展开，再收起中途反向。Mock 的插值和假时钟相同；父宽度计算、子窗布局和收起条宽使用本版 Chromium 冷打代码。 |
| cases.json / pointer | 每条含 name、mode=fixed/float、user、cap、rtl、move、release、closing、origin_shift，可选 new_cap；DIP。move=null 表示未移动，release=null 表示真失捕获 | 设定按下时的屏幕坐标，再送实际 M160 SetInitialPosition、ReportResizeAmount、OnMouseCaptureLost 与本版 VTS OnResize。closing=true 表示开始退场后才终止手势。saved/writes/requests 是期望值，任何一项不符即红。 |
| cases.json / rpc | [原保存宽，请求目标宽，正在退场 0/1] | 预期返回及落盘均等于目标宽且不请求固定。默认请求在 126–400 范围内。 |
| frames.csv → Pion | scenario/stage/frame 为键，region/x/child 表示布局 DIP，visible/collapsed/flyout 是观测，snapshot_width 是宿主交付的逻辑宽度，viewport 为可选 ABI 值，presentation 为本版实际快照字段，缺失为空字符串 | 只从输入字段交付 UI；不把期望留白写入 store。每个可见帧读取 selected tab 所在行的绘制矩形，同时计算其相对区域的右缘。旧录制没有 x，直接比子窗内绘制几何。 |
| ../legacy-045/expected.csv | 原始 1,480 行。字段及各 stage 详见该目录说明 | 原生成器重编译后整份 CSV 逐字节对照。1,392 帧可见 × 2 个平台布局；隐藏帧也投递快照，跳过绘制。 |

| 已知反例 | 正确结果 / 失败表现 |
|---|---|
| 保存宽 400，可分配 260，钉住 | 稳定区域/子窗 260/255，行宽 245。已见子窗末帧跳 140、或子窗平滑但选中行 245→251→245。 |
| 固定宽 126–159，先悬浮再固定 | 旧宿主仅 0 表示不占位；126 和 159 的固定右边距为 2。旧宿主兼容保留历史快照语义。 |
| 300→336 后失捕获；按下未移动即失捕获 | 分别保存 336 一次、保留 300 且零写入。普通松手另看 release 自己的坐标，move=316/release=340 保存 340。 |
| 并发退场 | handle 捕获后取 force-collapse，或卡片在退场时收到 setSidebarWidth(320)。保住最后宽度，收起不能误变固定。历史实现存 400 或请求固定一次。 |
| 固定收起首帧 | 父版收起使用 2 DIP 手柄，region=3–5 仍有内容可见。400/260 的首帧 child=398、x=−140；只比子窗宽会漏掉选中行从父版 388 变 245。 |
| 钉住中取消再钉住 | cases.json 可加 handoff_ms（默认 75）。400/260、60 Hz 时 #250 曾在最后一次展开时出现区域 255→249→263→260，实际行右缘 248→242→255→253。检查外框及行右缘的每一帧方向。 |
| 300→0→126→159→160→300 | 每个平台用同一个 store、不带展示态字段连续应用六条快照。期望行宽 285/216/111/144/145/285，观测值见 sequence.csv。 |
| 新旧界面混装 | 旧宿主缺新字段时，走 #237 的占位路径；旧 UI 忽略新字段。输出分别在 old-host-new-ui 与 new-host-old-ui。 |

采样的边界：宿主使用生产代码的尺寸/状态发布片段；鼠标和计时器、分配器外部提供的窗口与视图尺寸、JSON 以外的 Chromium 子系统由夹具模拟。源码结构不再匹配会报适配错误；不支持的新 ABI 应扩展 mock 和 Pion 输入适配后再作结论。所有比较均在同一次运行、相同坐标系下进行。
