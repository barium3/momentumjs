# 插件回归记录 · 2026 年 12 月

测试平台为 Intel macOS、After Effects 25.6 SDK，Metal 设备为 AMD Radeon Pro 555X。开发安装验证指向临时 Adobe 目录。Windows 的安装和构建代码已更新，Windows CPU、CUDA、OpenCL 和 WebView2 仍需在 Windows 上验收。

完整 Debug 构建通过 15 项原生 CTest、20 项 JavaScript 工作流检查、真实 WebKit 分析进程测试、Metal 像素读回和临时目录安装、卸载检查。临时安装的插件以及分析程序均与本次构建的二进制哈希一致。

本机 Debug 构建使用的 Homebrew FreeType 和 HarfBuzz 要求 macOS 14；构建配置的最低目标是 macOS 11。本次实测无法确认这份 Debug 二进制在 macOS 11–13 上可加载。

旧工程迁移的实机案例覆盖静态绑定和三个来源关键帧。包含有效与已删除来源的混合工程，以及完全无界面渲染机首次打开旧工程，尚未做独立宿主验收。

| 项目 | 原始触发条件 | 修复位置和验证 |
| --- | --- | --- |
| 素材写入 | 打开字体，按键后失焦或关闭面板 | `js/ui/files/` 用文本格式白名单控制编辑、自动保存和最终写入。复制自带 Futura.ttc 后模拟打开、按键、切换和关闭，SHA-256 保持一致。未知二进制、JS、JSON、CSV 和草稿也有回归。 |
| 构建和安装 | SDK 25.6 修改参数字段名；本机同时有旧 Universal Release 和新 Debug | `parameters.cpp` 使用 SDK 字段宏，`scripts/install-dev.sh` 传入本次构建路径。Xcode 生成完整插件和独立分析程序。旧 Release 在场时，临时安装后的两个二进制分别与新 Debug 产物的 SHA-256 一致。组合发行脚本用 Windows 占位产物验证了归档结构及缺少 helper 时的失败路径。 |
| Bitmap 时钟 | 首次显示又多执行一次 draw | `scripting/runtime/core.cpp` 将初始化和首次绘制组成第 1 帧。真实 JS 测试覆盖 30、30000/1001 fps、非零段起点、Soft Cue、Restart、循环控制和显式草图帧率。 |
| 透明静态画面 | 只有 setup、没有显式 clear 的透明矩形 | CPU 和 GPU 规划在各采样时刻取得同一份完整场景，半透明像素在倒序读取时保持不变。 |
| 可变图片 | 同一帧两次绘图之间修改像素 | `scripting/api/image.cpp` 和离屏绘图路径冻结每条命令所见的版本。实际 Metal 输出和 CPU 逐通道比较，覆盖原图、改色、离屏绘制、updatePixels 和透明像素。 |
| Vector 状态 | pos += 3 在连续求值、跳帧与冷启动时结果不同 | `bundle/includes/structure.js` 在同一作用域从起点重放，按历史时刻读取控制器。回归覆盖 3、6、9，嵌套对象、闭包、noLoop 和乱序。已有 Vector 合成需要重新 Run 才会更新生成的表达式。 |
| 编辑带素材的工程 | 首次 Run 后修改注释，图片路径被重复拼接 | `js/ui/codeBundle.js`、资源校验和原生加载分别保存原文并解析运行路径。04_tintedImages 仅改注释后，Base Code 和 0.5 秒的 Code Cue 提交并重新打开，源码和相对路径一致。这个案例使用实际 JSX 流程和 AE 通知替身。另用真实 WKWebView 分析、面板编译代码和真实 AE 的 JSX、原生入口分步联调，以含中文、空格和井号的相对路径加载 PNG 和 JSON。Run、改 Base、1 秒 Cue 和倒序回到第 0 秒的四张 32×32 输出逐像素为红、绿、蓝、绿，工程保存成功。该联调未点击 CEP 面板按钮。 |
| Getter 所属图层 | 复制或移动效果所在图层，仍用旧 owner 换算时间 | `controllers/getter_sampling.cpp` 按这次效果调用的 effect_ref 取得所属图层和合成。AE 中复制并删除原层，将副本起点改为 0.2 秒、时间伸缩改为 150%。播放头分别停在 0、1、2 秒，每次倒序请求 1.4、0.8、0.5 秒，九帧的 RGBA 均与基准一致，播放头位置保持原样。旧工程在 AE 的 UI 空闲时自动迁移。实测打开无辅助层的静态和 A → B → A 旧工程，全程未手选来源，四帧逐像素一致。另存后核对了八份绑定记录，唯一新增字段是辅助层 ID，同一来源只建立一个辅助层。渲染农场可使用在桌面 AE 打开并保存过的升级工程。 |
| 动画与跨合成 Getter | 请求同一帧却随播放头移动被裁切，或绑定 A → B → A | 绑定时创建受管理的辅助层，渲染按采样时刻读取来源。AE 实测跨合成移动矩形、同合成 A → B → A 保持关键帧、源图层修改后的父级位移、旋转表达式、50% 和 0% 透明度、200% 源时间伸缩。渲染队列的 11 张 TIFF 均通过逐像素对照。含活动效果、蒙版或 3D 变换的图层需要使用独立预合成作为来源。 |
| 历史缓存 | 10 MiB 预算下，12 帧 1080p 的像素长期驻留约 95 MiB | `scripting/runtime/frame_cache.cpp` 按共享分配计费并无损换出。该用例历史常驻峰值 8,298,040 字节。单次重放同时引用全部 12 帧时，像素仍需 99,532,800 字节，独立测试进程 RSS 峰值 100,691,968 字节。控制器快照共享分块，没有控制器的时间线不分配历史采样。共享图像只落盘一份，重复编辑会截断无效尾部；macOS 正常和强制终止后均无归档路径残留。 |
| 面板无法中断 | 用户循环或长时间单次调用阻塞 CEP 计时器 | `js/ui/editor/analysisJobs.js` 调度独立的 `MomentumAnalysis`。macOS 原生 WebKit 通过正常分析、异常、Escape、关闭、单次 WebAssembly 调用超时和恢复测试。面板只传素材清单，子进程在同一任务读取了 25 MiB JSON、26 MiB JPEG 和中文名 TSV。12 个示例的 12 次 Bitmap 和 9 次适用 Vector 分析，其图层槽位、控制器配置和控制台输出均与旧面板一致。取消和失败在 AE 应用之前终止。 |

## 宿主验收中补修的问题

- AE 有时会在删除效果后继续保留序列句柄。清理辅助层改为在空闲时观察工程编辑版本，移动播放头不会触发项目扫描。真实 AE 中，保留一个副本时两个共享辅助层均保留，移除最后一个引用后再检查，数量降为零。
- AE 对半透明图层先量化 8 位像素覆盖率，再应用图层不透明度。原实现一次性舍入，使旋转图层边缘的 alpha 偏差 1。修复后重开工程，90° 旋转、50% 不透明度的小图层在 0.5 秒和 0.8 秒的输出，以及带父级的半透明对照帧，均与 AE 单层基准完全一致。
- 在 AE 25.6 中，保存刚添加 Momentum 效果的项目可触发空序列句柄。旧代码在 `PF_Cmd_GET_FLATTENED_SEQUENCE_DATA` 返回错误 512，AE 放弃保存。修复位于 `src/plugin/host/sequence_data.cpp`。原生回归 `momentum_project_sequence_save` 对空句柄和已有会话分别执行保存与重建，并检查输入句柄所有权及新会话身份。真实 AE 已成功保存空效果、静态绑定及 A → B → A 动画绑定工程。动画工程关闭再打开后，从停在 2 秒的播放头乱序提取了 1、0、0.5 秒三帧，RGBA 均与基准一致，播放头位置保持在 2 秒。

## 复验入口

- `ctest --test-dir build-dev -C Debug --output-on-failure` 运行原生套件。在使用默认构建目录的工作区，将 build-dev 换为 build。
- `build-dev/Debug/momentum_bitmap_runtime_frames_test --metal` 用实际 Metal 设备读回像素。
- `node scripts/check-analysis-process.mjs build-dev/Debug/MomentumAnalysis` 运行独立分析进程。其他面板和代码生成检查在 `scripts/check-*.mjs`。
- `sh scripts/check-install-workflow.sh` 在临时目录验证安装、保留用户数据和卸载。
