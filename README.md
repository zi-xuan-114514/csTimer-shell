# csTimer 桌面壳（C++ + WebView2）

把本地 csTimer 源码目录直接跑在一个独立的桌面窗口里，不打包浏览器、不需要本地 Web 服务器。

## 产物

- `csTimerShell.exe` —— 约 300 KB，双击即用（图标与版本信息已嵌入）
- 依赖系统自带的 **WebView2 Runtime**（本机已装 158.0.4370.45）

## 构建

```
build.bat
```

脚本会自动调用 `vcvars64.bat`（VS18 Community + MSVC 14.51）、编译 `src/main.cpp`，
并静态链接 `_sdk\pkg\build\native\x64\WebView2LoaderStatic.lib`，所以运行时不缺 DLL。

## 运行

默认行为是自动探测源码目录，顺序为：

1. `--root=指定目录`
2. 程序同目录下的 `web\`
3. 同级目录 `..\cstimer-src\src`（当前就是 `F:\cstimer-src\src`）

找到目录后用 `SetVirtualHostNameToFolderMapping` 把它挂成 `https://cstimer.local/`，
首页优先 `index.local.html`，其次 `index.html`。

命令行参数：

| 参数 | 说明 |
| --- | --- |
| `--root=D:\path\src` | 指定要加载的源码目录 |
| `--url=https://...` | 跳过本地目录，直接加载远程地址 |
| `--doc=index.html` | 指定首页文件名 |
| `--dev` | 启动后立刻打开 DevTools |

键位：**F12** 开 DevTools；**Ctrl+Alt+T** 切换窗口置顶；**F5 / Ctrl+F5** 重载页面。

## 标签页与分屏

壳层首页现在是 `src/shell.html`（构建时自动复制到运行根目录），csTimer 本体跑在它下面的 iframe 里：

| 操作 | 效果 |
| --- | --- |
| **Ctrl+T** / 顶部 `＋` | 新建标签 |
| **Ctrl+W** / 标签上的 `×` | 关闭标签 |
| **Ctrl+\\** / 顶部 `◫` | 当前标签左右分屏（中间分隔条可拖） |
| **Ctrl+Tab** | 切到下一个标签 |
| **Ctrl+R** / 顶部 `↻` | 重载当前标签的页面 |
| 双击标签名 | 重命名 |

标签结构（名称、数量、是否分屏、分屏比例、当前活动标签）存在 csTimer 的 localStorage 里，
也就是 `userdata\` 目录下，跟着 exe 一起备份即可。

注意两点：分屏两块 iframe 共享同一份 localStorage，所以看到的是**同一批成绩**（不是两套独立 session），
需要分开记成绩请用 csTimer 自带的“分组”；另外键盘操作只作用于**最后点击过的那一块**。


## 改代码的工作流

1. 改 `F:\cstimer-src\src\js\` 下任意文件（比如 `stats/timestat.js`）
2. 回到壳窗口按 `Ctrl+F5`
3. 不生效就先看 DevTools 的 Application → Service Workers，必要时 Unregister 再刷新

设置和成绩存在 `userdata\`（WebView2 用户数据目录），跟着 exe 一起走，可整目录备份。

窗口位置/尺寸/最大化/置顶状态存在 `window.ini`，正常关闭时写入；窗口被挪到屏幕外时会自动回退到居中。

## 为什么不用本地 HTTP 服务

Chromium 158 会把 `http://127.0.0.1` 自动升级成 `https://`，导致纯 HTTP 服务直接报
`ERR_SSL_PROTOCOL_ERROR`。虚拟主机映射由 WebView2 内部签证书，天然是可信的 https 源，
既不占端口也不会有端口冲突。

## 目录说明

```
cstimer-shell\
├─ csTimerShell.exe     编译产物
├─ build.bat            一键构建
├─ src\main.cpp         全部逻辑（窗口 + WebView2 + 映射 + 日志）
├─ tools\make-local-html.ps1   把 csTimer 的 src\index.php 展开成 index.local.html
├─ _sdk\pkg\            WebView2 SDK 1.0.4370.26
├─ userdata\            WebView2 用户数据（设置/成绩）
└─ shell.log            每次启动的日志，排查问题用
```

`index.local.html` 生成在 `F:\cstimer-src\src\` 下，`index.php` 原文件不动。重新生成：

```
pwsh -File tools\make-local-html.ps1
```

## 许可

csTimer 本体是 GPLv3（`F:\cstimer-src\LICENSE`），这个壳只是加载它的页面、不改其源码。
若将来分发整包，需一并遵守 GPLv3。
