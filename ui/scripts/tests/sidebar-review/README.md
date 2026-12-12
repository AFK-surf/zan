# Zan 侧栏宿主回归探针（Chromium 160.0.8195.19）

给同时改 Chromium 宿主与 Pion 侧栏的 PR 使用。它分别冷打基线和候选的补丁，编译布局/输入的生产方法或片段，把每个可见布局采样交给实际 Pion 控件树，然后比较选中行的绘制矩形、区域内右缘以及用户宽度写入。返回 **0** 表示所选契约通过，**1** 表示发现产品差异，**2** 表示输入、编译、源代码适配或取样未完成。每种模式使用一个新输出目录。

### 运行

准备 Python 3.9+、Git、tar、Node、C++20 编译器和 Zan 为对应提交固定的 Pion/Invar 工具链。使用两个已获取的 Git SHA。脚本在输出目录创建临时源码副本，所有结果均在本机。以下为 macOS/Linux shell 命令。

```sh
KIT=ui/scripts/tests/sidebar-review
python3 -I "$KIT/../legacy-045/generate.py"
python3 -I "$KIT/review.py" --repo . --mode presentation --base 5e0c190 --head 2dadbd6 \
  --invar ./ui/deps/invar --chromium-src /path/to/chromium/src --out ../review-presentation
```

- **legacy** 逐条读 `../legacy-045/expected.csv`。两个 UI 都只接收旧宿主的 sidebarWidth，1,480 帧中每个可见帧都在 macOS 与 Windows 布局分支画一次。B1 发界面包时可单独跑此项；无需 Chromium 源码。
- **presentation** 逐帧检查浮出卡片标志、快照里实发的字段与绘制留白，并把两份 host 记录交叉投给两份 UI，验证两个混装方向。给声明展示态但不改宽度的 PR 使用。
- **geometry** 对照两版固定态全程，检查悬浮及钉住各帧的选中行宽、稳定宽度和受限窗口末帧，另核查真实横向分配和固定拖动。给 B2 使用。
- **drag** 在 geometry 基础上加失捕获、退场、RTL、移动屏幕原点及绝对调宽 RPC。固定事件始终与基线对拍。父版若已有未解决的 pin 抖动，summary 会分别列出几何和输入失败。
- **cold-inputs** 只把 `--head` 冷打到输入清单列出的固定 Chromium 文件上（`cold_inputs.mjs`：补丁目标加补丁器引用的只读源码，如 `childProbeSources`），不需要 `--base` 和 Invar。CI 的 Sidebar Review Cold Inputs 跑这一项和 `cold_inputs_test.py`。
- Chromium 源码可为本地 Git 仓（按清单 commit 读对象），也可为可信的同版本干净文件快照；省略路径时按清单中的 Chromium commit 从 Gitiles 取所需文件。Invar 路径校验钉住的 Git SHA。宿主符号或 Pion 接口改名后，需更新对应抽取器；工具保留生成的 C++ 供逐行核对。

### 读取结果

先看 `summary.json` 和 `failures.csv`。按 scenario/stage/frame/platform 在 `{base,head}/paint.csv` 定位画面，用同组 `frames.csv` 查看父区域、子窗 x、宽、可见性与快照值。需要复现原始输入时看 `cases.json`；分配和指针事件分别见 `allocation.csv`、`pointer.csv`、`rpc.csv`。每个组合都留有 Pion 日志；源码哈希和展开后的 C++ 与测量结果放在一起。

证据属于 M160 生产方法 + Mock host 和真实 Pion 控件树的 display list。每个可见帧记录完整绘制矩形；可见裁剪需结合子窗 x、父区域、平台原生合成结果解释。窗口系统、捕获顺序与动画时钟由夹具驱动，Pion 的两套布局分支在同一台机器运行。真实 Chromium 首帧呈现、GPU 合成和跨显示器捕获仍由发版线验收。输入字段、独立断言及历史反例见 [INPUTS.md](INPUTS.md)。

历史自检可运行 `python3 -I "$KIT/selftest.py" --repo . --chromium-src /path/to/chromium/src --out ../review-controls`。仓库需要包含脚本中五组 Git 对象。依次核对旧宿主兼容、混装、固定收起、连续反向、退场失捕获。三组历史负例分别验证了预期的失败规则才算自检通过。

本包随附的 `legacy-045` 是 #237 当时的冻结基线；`fixtures/motion.cc.in` 的窗口与输入替身、假时钟取自 Zan 的布局回放。生产布局/发布/指针代码由 `host.py` 从每版冷打结果抽取。输入历史阶段遵循 M160 的 kExpand/kCollapse 与 hover 序列。

用 `--mode geometry --sweep` 加测不同保存宽、分配上限及非对称中断时刻。每次改变方向时，前一手势的末帧也参与外框和选中行右缘的单调比较。
