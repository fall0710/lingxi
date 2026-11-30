# 灵犀 Lingxi

灵犀把你在 Windows 客户端或网页上演示的操作保存为可编辑的 Skill。下次给它一句指令和这次的数据，就能调用同一个流程。例如，先演示一次物资入库，保存为「登记入库」；下次附上新的 Excel，说「用登记入库处理这张表」，在提交前核对目标和填写结果。

| 你想做什么 | 从哪里开始 |
| --- | --- |
| 第一次录制、修改规则或继续暂停的任务 | [Skill 使用及验收](docs/Skill%20使用及验收.md) |
| 在 Windows 上从源码构建和运行 | [检查环境](#检查环境) · [运行桌面 Agent](#运行桌面-agent) |
| 反馈问题、贡献代码或运行 PR 同款测试 | [贡献指南](CONTRIBUTING.md) |
| 了解使用、修改和分发灵犀的条件 | [开源许可](#开源许可) |

目标窗口能否录制和回放，取决于应用实际提供的控件、浏览器页面和读回结果的方式。反馈兼容性问题时，可以提供合成例子、灵犀版本和界面提示。

## 检查环境

在工作区根目录运行环境脚本。它使用 VS 安装器自带的 `vswhere` 定位 Visual Studio 2022，检查 x64 MSVC、Windows SDK、CMake、Ninja、Python 和已知路径下的 Qt。加 `-CheckQtConfigure` 可验证正式预设的 Qt 6 查找过程。Qt 6 套件可通过参数 `-Qt6Prefix` 或环境变量 `QT6_PREFIX` 指定。

```powershell
.\tools\Check-Environment.ps1
.\tools\Check-Environment.ps1 -CheckQtConfigure
```

已验证的组合包括 Windows 11 x64、Visual Studio 2022 Community、MSVC 19.44、Windows SDK 10.0.26100.0、CMake 3.31、Python 3.12 和 Qt 6.11.3 MSVC 2022 64-bit。正式预设通过 `QT6_PREFIX` 选择套件。

从 Visual Studio 2022 的 Developer PowerShell 构建并运行带 Qt Test 的验收目标。其他机器应将路径换成当地的套件路径。

```powershell
py -3.12 -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r requirements-skills.txt
.\.venv\Scripts\python.exe -m playwright install chromium
$env:QT6_PREFIX = 'C:/Qt/6.11.3/msvc2022_64'   # 换成本机 Qt 套件目录
cmake --preset windows-msvc "-DPython3_EXECUTABLE=$PWD/.venv/Scripts/python.exe"
cmake --build --preset windows-msvc-debug --parallel
ctest --preset windows-msvc-ci
```

## 运行桌面 Agent

从上面的正式预设构建后，启动应用。

```powershell
$env:Path = "$env:QT6_PREFIX/bin;$env:Path"
.\build\windows-msvc\Debug\lingxi.exe
```

### 录制、编辑和运行 Skill

1. 在 **Skills** 页勾选要录制的 Windows 窗口。网页流程从同一页打开录制浏览器。启动录制后可在所选应用间切换，完成一次演示，然后停止。
2. 停止录制后，先在 Skill 库核对灵犀从演示里整理的资料匹配、选中状态、提交确认和结果验证。点选建议即可修改对应步骤或资料。新增或修改默认值时，勾选确认再保存。跨应用粘贴使用本次运行内的复制数据。
3. 输入一句话调用已保存的 Skill，可以附加 XLSX 或 PDF，也可以直接给出如 `批次：BX-16；库区：C4` 的数据。灵犀按调用时最新版本执行。缺失或冲突的字段集中补充，提交确认展示目标和从应用实际读回的值。
4. 如果运行暂停，先看历史项中的具体步骤。修复目标状态后可以重试。可能已发出的提交只重新核对结果。重启后从运行历史继续。

同机运行需要目标应用保持在可验证状态。浏览器使用独立 Edge/Chromium 配置文件，网页变更后需要能唯一定位控件。Windows 消息回放依赖目标窗口对 Win32 与 UI Automation 的支持。OCR 在本机进行，需要 Tesseract 的 `chi_sim` 与 `eng` 语言数据。已安装 Edge 可直接使用，缺少 Edge 或其他 Chromium 时可在该 Python 环境运行 `python -m playwright install chromium`。

外部字段匹配通过进程环境配置 `DEEPSEEK_API_KEY`，只投影通用字段、类型和随机引用。字段可通过 `publicLabel` 指定允许外发的通用名称。使用 `source` 可以在本地直接指定新数据从哪个列或标题读取。可选本地模型使用 `LINGXI_LOCAL_MODEL_PORT` 和 `LINGXI_LOCAL_MODEL_NAME`，位置固定为 `127.0.0.1` 的 `/v1/chat/completions`。原始附件和业务值在本机保留。更多步骤、异常分支和验收命令见 [Skill 使用及验收](docs/Skill%20使用及验收.md)。

### 用自然语言规划操作

1. 选定目标窗口，进入「运行流程」。描述希望得到的结果，再点「AI 规划操作」。
2. 允许发送通用控件类型和临时引用。可以使用进程环境中的 `DEEPSEEK_API_KEY`，也可以在界面临时输入密钥。指令、已完成的操作和页面原文在本机处理。
3. 核对操作和验证条件，点「确认并执行」。灵犀会选中目标选项、核对开关状态或等待按钮成功提示。读取步骤会把界面文字显示在运行页。若计划需要观察新页面，本轮完成后可点击同一个按钮继续同一任务。下一轮规划参考已确认的操作和新的窗口快照。

自建的知识库夹具在构建目录中为 `lingxi-library-fixture.exe`。选定该窗口后可输入「切换到 Release notes，只显示变更，然后读取更新后的摘要。等摘要出现 Release notes | Changes only 后再读取」。验收检查窗口状态及灵犀的实际回读均为 `Release notes | Changes only | New offline search`。

AI 规划操作使用一个选定窗口的 UI Automation 信息。每轮最多八步，按钮需要同一窗口中的可验证文本变化。多窗口、自绘控件及视觉操作仍需后续支持。

### 识别表单并理解附件

读取文字版 PDF 需要本机 Python 3.12 与 `pypdf`。手工填写参数无需 PDF 解析依赖。

1. 打开目标应用并选定窗口。进入「运行流程」，点击「识别当前表单」。灵犀会读取这个窗口暴露的可编辑控件，以及 UI Automation 关联或邻近的标签。当前字段值不参与识别。
2. 点击「AI 理解附件」，选择文字版 PDF、UTF-8 文本或 JSON。解析和回填在本机完成。需要外部匹配时，客户端只发送通用字段名、字段类型和临时引用。
3. 核对 AI 建议的值及提取文本中的行号。空白字段会保留原状。点击「确认并填写」，执行器按已识别的控件定位填值并读回验证。

主动识别无需存在已录制流程，适用于标签可以从选定窗口识别的标准控件。它会生成当前窗口的填值计划。涉及提交、导出等按钮的操作可通过下面的已保存流程及成功条件执行。

### 录制自绘窗口的点击

选择目标窗口后，在「录制与编辑」点「视觉录制」。看到开始提示后切回目标，稍等片刻，点击一个会改变页面的位置。每次点击后等画面稳定，再继续下一步或返回灵犀停止。核对步骤后命名保存。

回放前把窗口恢复到演示时的尺寸和起始页面。执行器会核对所选窗口、点击点附近和整页画面的特征，并在点击后核对结果画面。只保存低分辨率画面特征和窗口内的位置，视觉录制无需模型服务。当前支持单窗口左键单击及可区分的页面变化，动态内容、窗口尺寸变化和系统拒绝截图或输入时，流程可能暂停。

视觉录制在会话内接收 Windows 的鼠标按下和松开事件。选定窗口的内容区也包括嵌在该窗口内的独立渲染子窗口。录制只保存发生在该窗口内容区内的完整单击。

可用构建目录下的 `lingxi-canvas-fixture.exe` 试录。它的按钮和页面用绘图实现，可从 Overview 依次打开 Workbench 和 Archive。

## 录制并复用工作流

1. 先打开目标应用。在灵犀点「选择目标窗口 · 3 秒」，三秒内切到目标应用。回到灵犀时确认显示的是那个窗口。
2. 点「开始录制」。看到「正在录制」后，切到已选窗口演示填值、列表选择、开关切换或鼠标点按钮。等待目标显示结果，再回到灵犀点击「停止」。动作需要由目标程序通过 Windows UI Automation 暴露。
3. 检查步骤顺序并命名输入参数。按钮步骤需要选择录到的文字变化控件，并填写成功提示中稳定出现的片段。确认后保存流程。若步骤顺序需要修正，可以上移、下移或移除。
4. 在「运行流程」页输入指令，例如 `使用「客户资料登记」处理这份附件`。也可在左侧双击已保存的流程。选择 AI 语义分析、同名字段读取或手工填参。选择对应的目标窗口，核对后点击「确认并运行」。

同名字段模式在本机处理 `字段名: 值` 这样的文本，以及同名 JSON 属性。AI 模式根据内容和表单标签判断字段含义，并对原文引用、目标字段和可确认的值逐项校验。手工模式可直接补齐缺失数据。流程定义保存应用身份、控件定位、参数名和成功条件。录制时填写的字段值和运行附件内容不写入流程库。

通用层当前覆盖 Windows UI Automation 可识别并能唯一定位的输入框、单选列表和鼠标按钮。按钮验证需要同一窗口中有稳定 ID 的文字控件，且本次动作后出现配置的成功提示。点击结果未知时，后续运行需要先登记人工核对。跨窗口步骤、快捷键、纯自绘控件和 OCR 仍是独立的待覆盖能力。

## 使用内置简历演示

使用开发环境运行时，需要 Python 3.12 和 `pypdf`。从上面的正式预设构建后，通过以下命令启动。

```powershell
python -m pip install -r requirements-resume.txt
$env:Path = "$env:QT6_PREFIX/bin;$env:Path"
.\build\windows-msvc\Debug\lingxi.exe --resume-demo
```

1. 点击「演示简历录入」。看到录制提示后，在打开的自建测试窗口填入三项合成信息，再点击「保存候选人」。
2. 回到灵犀，输入流程名「简历录入」，点击「保存录制」。流程保存在本机 SQLite 中，重启后可继续使用。
3. 输入「使用简历录入操作帮我把这个简历录入到系统中」，选择另一份文字版 PDF，点击「解析并预览」。
4. 核对或补上姓名、电子邮箱和电话，点击「确认并录入测试系统」。可以通过「打开测试系统记录」查看本机模拟目标保存的内容。

当前自然语言采用本地流程名和意图匹配。多条匹配时需要指定流程名。PDF 在本机解析，支持 `Name / 姓名`、`Email`、`Phone / 电话` 等文字字段。冲突或缺失的值保留给用户修正。扫描件和加密 PDF 暂无自动提取。客户端数据库只保存步骤和运行状态，测试目标会把用户提交的候选人信息保存到其本地记录目录。

录制当前绑定自建简历窗体的可访问字段与保存状态。它按轮询观测到的次序生成字段步骤，并在保存确认后结束。第三方目标需要对应的窗口验证、控件定位与结果条件。旧报表工作流仍可使用以下原生回放入口。

## 构建与验证原生里程碑

在 Visual Studio 2022 的 Developer PowerShell 中执行以下命令。编译需要 Windows SDK 的 UI Automation 和 C++/WinRT 标头。桌面测试会启动仓库自带报表程序，并需要一个已解锁的交互式 Windows 桌面。

```powershell
cmake --preset windows-native
cmake --build --preset windows-native-debug --parallel
ctest --preset windows-native-debug
```

单独回放两组数据可运行以下命令。每次运行生成独立目录，命令末尾打印路径、运行状态和最后确认的步骤。

```powershell
python tools/run_report.py 2026-11-24 华东
python tools/run_report.py 2026-11-25 华南
```

| 本次报表日期 | 地区 | 预期订单数 |
| --- | --- | ---: |
| 2026-11-24 | 华东 | 12 |
| 2026-11-25 | 华南 | 7 |

运行目录默认在 `build/windows-native/evidence` 下，包含 `report.csv`、`events.jsonl`、`journal.sqlite3` 和 `worker.stderr.log`。CSV 表头为 `report_date,region,order_count`。SQLite 中的 `runs` 有版本、参数快照、产物路径和终态，`run_steps` 有每步耗时、阶段和执行确认状态。原生夹具使用预先分配的运行目录模拟报表导出。

## 模块边界

- `src/workflow/` 解析版本、参数、动作、前置条件与成功条件。当前报表配置校验六种动作及夹具的七步顺序，并将控件 ID 绑定到对应业务步骤。未指定 `onFailure` 时暂停流程。
- `src/automation/windows/` 以目标进程、窗口类名和窗口句柄为边界，通过 Windows UI Automation 的 Value、SelectionItem、Toggle 和 Invoke 模式操作控件。
- `src/worker/` 在独立 COM MTA 线程执行。标准输入输出用 UTF-8 JSON Lines，标准错误保存进程诊断。每次会话持有已解析的参数和工作流副本。
- `tools/run_report.py` 是原生验收驱动，负责创建运行目录、启动夹具和执行器、持久化 SQLite 日志和管理子进程。Qt 客户端通过 QProcess 消费同一执行协议。桌面任务规划适配器只收到控件摘要和临时引用，Qt 用本机的控件定位信息校验引用并生成可执行步骤。

执行器接收 `validateWorkflow` 或 `startRun`。每次请求都有 `schemaVersion` 和 `requestId`。收到 `stepReady` 后，驱动先提交步骤开始记录与执行确认意图，再发送带 `sessionId`、`stepId` 和一次性 `token` 的 `continueStep`。执行器再次检查窗口与控件，完成动作及验证后返回 `stepResult`。驱动使用 `cancelRun` 请求安全停止。执行器退出时，未得到结果的执行确认保留为 `outcomeUnknown`。

查询需观察到刷新序号增加，并核对日期和地区。导出需核对本次 CSV 的表头、日期、地区及观察到的订单数。导出已可能发出时，超时用只读核验处理。执行器中断时，驱动也可调用独立的 `verifyArtifact` 核对已授权的导出步骤。产物验证不通过时，日志保留最后确认的步骤和产物路径。

## 查看 DeepSeek 草稿提案

先按上面的命令回放一组合成报表。把该次运行的 `events.jsonl` 路径传给以下命令。PowerShell 7 的 `Read-Host -MaskInput` 可以交互输入 API 密钥。

```powershell
$env:DEEPSEEK_API_KEY = Read-Host 'DeepSeek API key' -MaskInput
try {
    python -m tools.suggest_report '<本次运行目录>/events.jsonl'
} finally {
    Remove-Item Env:DEEPSEEK_API_KEY -ErrorAction SilentlyContinue
}
```

验收驱动启动独立的 Python 适配进程，通过 UTF-8 JSON Lines 调用 `suggestDraft`。DeepSeek 只接收已识别的报表步骤 ID、操作语义和观察状态。日期实际值、订单数、路径和原始事件留在本机。适配器用 `deepseek-flash` 生成步骤名称、运行时参数绑定和检查条件。客户端校验请求 ID、步骤引用和编辑字段，并把提案标记为待确认。模型未配置、请求失败或返回不合规内容时，可继续查看本地规则提案。

## 验收范围

通用流程、内置简历录入、报表回放和 AI 草稿预览通过自建夹具验证。正式版本发布和真实业务试点仍需验收。真实业务试点需要已授权的目标软件、测试账号和样例数据。

## 开源许可

灵犀自有代码采用 GNU Affero General Public License 第 3 版（SPDX 标识 `AGPL-3.0-only`）。完整条款见 [LICENSE](LICENSE)。

第三方组件按各自的许可分发。制作安装包时，请核对实际随包提供的 Qt 模块和 PDF 组件的许可要求。[Qt 许可说明](https://doc.qt.io/qt-6/licensing.html) · [PyMuPDF 许可说明](https://pymupdf.io/licensing)
