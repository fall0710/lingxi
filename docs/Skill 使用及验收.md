# Skill 使用及验收

## 保存一份可以复用的 Skill

从主界面的「录制」选择 Windows 窗口，网页操作从「打开录制浏览器」进入。可以勾选多个目标。保持授权窗口打开，开始录制后演示，停止后核对灵犀整理的建议。给 Skill 命名并保存。如果系统中的某个动作会正式写入数据，核对该动作的提交确认和结果读回条件。系统会等用户核对实际数据及目标，再执行这个动作。

录制将文本输入转成参数，键盘快捷键、点击、悬浮和窗口或网页目标进入步骤。跨应用复制用运行内的数据缓冲，在目标粘贴时按执行器支持的方式填入。网页执行适配器使用自己的浏览器窗口和配置文件。同一页上需要唯一匹配目标控件。执行 Windows 后台动作时，目标窗口要仍可识别且处于可操作状态。

Windows 录制包括让所选窗口进入前台的那一次点击，以及该窗口同一进程中的所属对话框。窗口标题在录制期间可以变化。若返回空录制，界面会区分所选窗口收到的输入次数、是否形成完整动作，以及有没有可定位的控件。按坐标录下的点击需要在保存前核对位置并补上结果验证。

对于实际嵌在所选窗口里的跨进程子控件，录制器保留鼠标点击，并在回放前复核主窗口、子控件重新绑定的进程和类名。跨进程嵌入控件的键盘输入暂不录制。空录制提示会区分 Windows 监听完全没有收到输入和收到输入但未匹配选定窗口。诊断只使用次数和桌面、进程权限状态。

如果在开始录制时看到「权限高于灵犀」，先尝试以普通权限重新打开业务软件。如果业务软件必须以管理员身份运行，且当前环境允许，请退出灵犀，再右键 `lingxi.exe` 选择「以管理员身份运行」。两种方式都是为了让录制器和目标窗口在同一权限级别运行。 [Microsoft 的 Windows UI 自动化权限说明](https://learn.microsoft.com/en-us/troubleshoot/power-platform/power-automate/desktop-flows/ui-automation/uipi-issues)

## 配置规则

在 Skill 库左侧搜索已有流程。右侧用「操作步骤」重命名、调整顺序或移除步骤，选择「提交前请我确认」设置人工核对，再用「设置结果验证」选择结果位置及需要核对的文字或资料值。若结果位置未出现在列表里，可在演示时点一次显示结果的位置，设置验证后再移除多出的点击步骤。

新录制会先打开「核对建议」。灵犀在本地按演示中的字段名称和控件格式建议怎么匹配资料，根据实际观察到的状态或完整编号建议怎么核对提交。点选一条建议即可修改对应的资料或步骤。遇到同名字段或结果证据不足时，界面会指出需要用户判断的位置。录制里输入过的值不会自动保存成默认值。

网页控件上实际关联的名称和分组也可作为匹配线索。同名字段可按对应的 Excel 工作表区分。可选本地模型会参考控件上下文以及附件里的原始表格或文字，处理名称不同的资料。点击列表项使它选中时，灵犀核对的是选中状态，回放看到已选中就直接继续。这类步骤无需提供资料。

当演示中的一个输入值在回执里首次出现时，可以用本次的新值核对提交。如果只看到某个结果位置变了，灵犀会把位置放进步骤里供核对。提交仍需要明确的查重和结果条件。

在「填写资料」可以修改名称、格式、附件列名、其他常见名称和默认值。新增或修改的默认值需要勾选确认后保存。保存后版本自动递增，运行中的版本固定。

以下是流程保存时对应的配置，业务用户可以在上述界面完成日常编辑。

| 成员 | 含义 |
| --- | --- |
| 字段 `label`、`aliases` | 本地匹配指令标签、XLSX 列或 PDF 文本项。 |
| 字段 `source` | 精确选取相应的数据源标签。 |
| 字段 `context` | 演示中的资料分组，可区分同名 Excel 栏位，也供本地模型理解字段。 |
| 字段 `type` | `text`、`date`、`integer`、`decimal`、`email`、`phone` 或 `boolean`。 |
| 字段 `default` | 本次没有提供候选值时使用。添加或修改时需要界面明确确认。 |
| 字段 `publicLabel` | 可用于外部字段匹配的通用名称。私人字段名留在本机。 |
| 步骤 `verify` | 从 `locator` 读回 `equals` 指定的固定文本或 `field` 指定的本次值。`contains: true` 用于局部匹配，`wholeValue: true` 进一步要求匹配完整编号或资料值。提交读回看到失败、重复或处理中时会等待核对。可通过 `target` 引用另一允许目标。 |
| 步骤 `when` | 前置读回不匹配时跳过当前步骤，无法读取时暂停。 |
| 步骤 `onBlocked` | `when` 匹配后跳转到 `goto` 指定的步骤。只在能确定之前动作状态时执行分支。 |
| 步骤 `reviewTarget`、`reviewLocator` | 到集中核对时从汇总页读回已填写字段。 |

从运行页输入 `使用「库存交接」处理这份附件`，或附带 `批次为 BX-16；仓位：C4`。首次配置完成后，通常只需提供本次数据。找不到确定输入时先完成可核对的步骤，再集中收集缺项。用户处理异常后可以从运行历史继续。上次提交可能已经发出时，只读取目标系统的结果。

正常的外部模型匹配只接收固定词汇表中的公共标签、类型和临时引用。Excel、PDF、OCR、金额和提交校验均在本机。本机模型可选择 OpenAI 兼容的 loopback 服务。若未安装 OCR 语言数据或本机模型没有可靠结果，缺项交给用户核对。诊断日志及证据使用合成数据，Skill 和真实运行历史保存在应用本地数据目录。

扫描 PDF 可以通过安装 `eng.traineddata` 与 `chi_sim.traineddata` 开启本地 OCR。把文件放到程序目录下的 `tessdata`，或用 `TESSDATA_PREFIX` 指向该目录。 [Tesseract 官方语言数据](https://github.com/tesseract-ocr/tessdata_fast)

本机合成测试中，黑体扫描件读回「华东地区」，微软雅黑样本一处读成「华乐地区」。扫描附件中的内容应在提交确认时对照原件核对。

## 验收命令

```powershell
cmake --build --preset windows-msvc-debug --parallel
ctest --preset windows-msvc-debug

$env:Path = "$env:QT6_PREFIX/bin;$env:Path"
$env:LINGXI_TEST_HEADED = '1'
.\build\windows-msvc\Debug\lingxi-skill-window-test.exe headedBrowserRecordsAndUsesSavedRule
Remove-Item Env:LINGXI_TEST_HEADED
```

默认测试包含真实浏览器和自建 Windows 夹具。`skill-cross-app` 把 Windows 表格控件里的数据读入本次运行的缓冲，使用录制得到的网页步骤填写并提交，再验证修改数据来源规则后的下一次结果。跨应用证据写在 `build/windows-msvc/evidence/skill-cross-app.json`。`skill-window` 检查 Qt 到打包 Python 服务和本地 SQLite 的联通。有界面验收通过 Qt 操作录制、保存和确认按钮，并在独立浏览器中读回写入结果。

构建本地 Release 部署目录后，可在其目录创建 `.venv` 并安装 `requirements-skills.txt`。`LINGXI_SKILL_PYTHON` 可指定其他 Python 3.12 环境。`LINGXI_DATA_DIR` 可用于使用独立的本地数据目录。

```powershell
cmake --build build/windows-msvc --config Release --target lingxi --parallel
cmake --install build/windows-msvc --config Release --prefix out/lingxi-skills-release
& "$env:QT6_PREFIX/bin/windeployqt.exe" --release --no-translations out/lingxi-skills-release/lingxi.exe
```

应用兼容性依赖实际控件和窗口状态。Windows 自绘内容、受保护窗口、需要成为前台的快捷键、Excel 自定义网格、网页浏览器地址栏、跨源 iframe 和应用自定义自动保存需要逐个验收。对可能自动保存的业务流程，应在授权测试环境确定写入发生的步骤，再设置提交关卡。
