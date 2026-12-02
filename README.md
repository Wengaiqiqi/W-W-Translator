# W&W 翻译

纯 C11 + 原生 Win32 API + WinHTTP 编写的轻量级 Windows 全局输入转写与划词翻译工具（无 WebView / Electron 依赖，常驻内存约数 MB）。

## 核心功能

1. **全局英文转写**
   - 在受支持的桌面输入框中输入草稿后，在设定时间间隔内（默认 `250ms`，可调范围 `120–450ms`）快速连续敲击三次空格。
   - 未划词选中时，读取输入框原文。等待期间，三个圆点显示在末句同一行、距句尾三个空格的位置。焦点和原文都保持一致，且控件支持写入时，转写结果直接回填。
   - 转写优先使用原生控件接口或 Windows UI Automation。QQ 等内嵌编辑器还可通过插入光标或最近点击的位置定位。Cage 中的 Claude 输入框通过 Cage 的剪贴板通道读取和回填。写回前核对原草稿。密码框和终端命令行跳过整框转写。

2. **划词翻译**
   - 用鼠标左键拖拽或双击选中文字，然后长按空格 1.3 秒。译文显示在选区旁的悬浮卡片中，选中的原文保留在原处；
   - 划词翻译与整框转写可在设置或托盘菜单中分别开启。设置中的「转写连击间隔」用于英文转写；
   - 可在设置或托盘菜单开启「划词后自动翻译」，松开鼠标左键就会显示译文；
   - 译文卡片支持拖动、滚动长文本、`[复制]`、`[置顶]`、`[✕]`，以及 `Esc` / 点击外部关闭。

3. **双协议支持（OpenAI & Anthropic）**
   - 支持 OpenAI Chat Completions 兼容协议（OpenAI、OpenRouter、DeepSeek、Gemini OpenAI endpoint、Ollama 本地模型等）；
   - 支持 Anthropic Messages 兼容协议（Claude 及各类兼容中转接口，自动过滤 `thinking` 块并拼接 `text` 输出）。
   - 模型名称可手动填写，也可点击「获取模型」后从下拉列表选择。
   - 模型请求默认关闭思考。遇到强制思考的模型时，请选择可关闭思考的模型。

## 编译与运行

使用带有 Windows SDK 的 Visual Studio Build Tools。在 x64 Native Tools Command Prompt 中进入项目根目录，运行：

```bat
build.bat
```

编译成功后，双击根目录的 `global_transcriber.exe` 打开设置。关闭设置窗口后，程序会继续在系统托盘运行。可用 `--silent` 参数直接启动托盘程序。

在「触发与交互」中打开「开机自启」并保存。之后登录当前 Windows 账户时，程序会直接启动到托盘。开关默认关闭。

运行 `build\test_core.exe` 执行核心测试。

### 构建安装包

使用 WiX Toolset 3，确保 `candle.exe` 和 `light.exe` 在 PATH 中。编译程序后，在项目根目录执行：

```bat
mkdir build\installer\payload
copy /Y global_transcriber.exe build\installer\payload\
copy /Y global_transcriber.exe.manifest build\installer\payload\
copy /Y src\app.ico build\installer\payload\
candle -nologo -arch x64 -dPayloadDir=build\installer\payload -out build\installer\Product.wixobj installer\Product.wxs
light -nologo -ext WixUIExtension -cultures:zh-cn -sice:ICE91 -out build\installer\WwTranslateSetup-x64.msi build\installer\Product.wixobj
```

## 配置文件（`config.json`）

在「模型与接口」中填好接口地址和凭据后，点「获取模型」即可下拉选择，也可直接手动填写模型名称。

配置保存在 `%LOCALAPPDATA%\WWTranslate\config.json`。首次运行会迁移可识别的旧版同目录配置。保存设置时 `api_key` 通过 Windows DPAPI 加密为 `dpapi:...`，手动编辑时也可填入明文 API Key。

```json
{
  "provider": "openai",
  "api_base_url": "https://api.openai.com/v1",
  "api_key": "",
  "model": "gpt-4o-mini",
  "triple_space_enabled": true,
  "triple_space_timeout_ms": 250,
  "selection_translate_enabled": true,
  "selection_auto_translate": false
}
```

- **OpenAI 兼容协议**：`provider` 设为 `"openai"`，`api_base_url` 可填 `https://api.openai.com/v1`、`api.deepseek.com` 或本地 Ollama `localhost:11434/v1`（回环地址省略协议头时自动补全 `http://`）。
- **Anthropic 兼容协议**：`provider` 设为 `"anthropic"`，`api_base_url` 可填 `https://api.anthropic.com`。
