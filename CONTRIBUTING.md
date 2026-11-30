# 参与灵犀开发

## 从反馈到合并

1. 遇到使用问题，选「报告问题」并写出复现步骤、预期和实际结果。提功能建议时说明任务，以及什么结果算完成。使用虚构名称和数据就足够。
2. 维护者在 Issue 里确认复现条件或验收例子。首个开发版本在 `dev`；在 `main` 建立前，请从 `dev` 创建短期分支，向 `dev` 提交 PR。每个 PR 聚焦一个问题，关联对应 Issue，写出验证命令和结果。
3. 每个 PR 和合并到 `main` 的改动都会触发 Windows CI。维护者结合检查结果和复现步骤审阅。涉及桌面输入的改动补上交互验收记录，合并后在 Issue 中告知修复版本。

## 在本地运行与 CI 相同的测试

在 Windows x64 的 Visual Studio 2022 Developer PowerShell 中，先按 [README](README.md#检查环境) 安装 Python 依赖和 Chromium，配置 Qt 并构建。CI 使用 Qt 6.8.3 的 MSVC 2022 x64 套件。执行以下命令可列出和运行所选测试。

```powershell
ctest --preset windows-msvc-ci -N
ctest --preset windows-msvc-ci
```

该预设使用合成数据、模拟模型响应、无头浏览器和 Qt 的离屏界面，覆盖工作流契约、附件解析、字段匹配请求、Skill 执行和 SQLite。CI 只需要读取仓库的权限。新增可在无交互桌面运行的用例时，在 CMake 中为它设置 `ci` 标签。

桌面录制、前后台切换、跨应用回放和实际导出另在解锁的 Windows 测试桌面上验收。完整 CTest 会操作合成夹具窗口。为启用其中的可见浏览器验收，在独立的测试桌面运行以下命令。

```powershell
$env:LINGXI_TEST_HEADED = '1'
ctest --preset windows-msvc-debug
```

[Excel 原生读回](tests/test_skill_excel.py)需要已安装的 Excel 和 Python 包 `pywin32`。[浏览器与其他窗口并行操作](tests/test_skill_browser_parallel.py)还使用 Tk，在独立桌面上设置 `LINGXI_GUI_ACCEPTANCE=1` 后用 unittest discover 运行。扫描 PDF 的 OCR 另需本地语言文件，见 [Skill 使用及验收](docs/Skill%20使用及验收.md)。反馈时标明实测环境、通过项、跳过项与原因。

## 准备提交

源码、构建预设、依赖清单、面向用户的文档、合成夹具及其测试随代码提交。真实附件可存放在被忽略的 `private-data/`。录制、运行数据库、日志、本地 Skills、密钥、构建输出和本机虚拟环境留在本地。分享证据时仅使用合成数据。

```powershell
git status --short --branch
git -c core.quotepath=false ls-files --others --exclude-standard
git diff --cached --stat
git diff --cached --check
```

发布时选定已验收的提交，打版本标签，在 Release 中附 Windows 构建包、主要变化和已知兼容性。发布前核对仓库的 [LICENSE](LICENSE) 和随包分发的第三方许可说明。
