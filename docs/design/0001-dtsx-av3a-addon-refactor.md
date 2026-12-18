# LibreELEC-Hades: Audio Vivid (AV3A) & DTS:X Profile 2 / DTS 重编码插件化重构实施方案

本文档面向后续负责实施代码的 AI Agent 与开发者，详细规定如何将 PR #3（`zhang1yun1:feat/dtsx-av3a-transcode`）从侵入式系统修改重构为 **“主系统轻量解耦桩 + 独立 LibreELEC Service 扩展插件”** 的标准架构。

> **前置规范**：主仓库所有修改必须严格遵守 [AGENTS.md](../../AGENTS.md)、[STANDARDS.md](../../STANDARDS.md) 与 [agent-upstream-sync.md](../agent-upstream-sync.md)（禁止自主跑全量镜像构建、禁止改动上游 `x86*` 补丁目录、所有源码修改持久化为补丁）。

---

## 1. 目标与设计原则

1. **零体积膨胀与零宿主机依赖**：
   - 彻底移除主镜像中强绑定的 141MB QEMU 源码、ARM64 glibc 库拷贝及宿主机 `aarch64-linux-gnu-gcc` 依赖。
   - 主镜像只保留通用的容器解复用、纯 POSIX 共享内存（SHM）客户端与 `dlopen` 桩代码，增量体积 < 200 KB。
   - 必须保证 `packages/multimedia/ffmpeg/package.mk` 中的 `ffmpeg:host`（`hades-check` 静态裁剪构建）不受影响。
2. **合规隔离与防规避保护**：
   - 主仓库严禁包含针对外部商业库的 `unlock_efuse_in_ram`（`mprotect` 篡改机器码）等反规避代码，规避 DMCA 下架风险。
   - `libavs3a` 涉及 AVS 工作组限制性参考软件许可，主仓库不打包该库与模型，也不在配置期与主镜像中 GPLv3+（`--enable-gpl --enable-version3`）的 FFmpeg 静态/动态强链接，改为运行时按需动态加载插件或用户目录下的动态库。
3. **兼容性与 Bug 修复**：
   - 修复原 PR #3 在 `libavformat/demux.c` 中的 `codec_id` 覆写、跳过 `fail:` 清理与缺少 `compute_pkt_fields()` 导致的时序/泄漏 Bug。
   - 修复 `av3a_parser.c` 缺少 `ff_combine_frame()` 导致的跨包分帧失效与伪同步问题。
   - 修复 `dtsx_p2_dec.c` 在未部署插件时每帧阻塞 1 秒的卡顿问题（改为 `decode_init` 快速探测失败 + 非 `EAGAIN` 的明确失败语义）。

---

## 2. 架构拓扑

```text
┌────────────────────────────────────────────────────────────────────────┐
│ 主系统镜像 (flhs0606/LibreELEC-Hades)                                  │
│                                                                        │
│  [FFmpeg 补丁: projects/Generic/patches/ffmpeg/x86/z-fork-01-*.patch]  │
│   ├─ Codec ID 与注册: AV_CODEC_ID_AV3A / AV_CODEC_ID_DTSX_P2 (宏保护)  │
│   ├─ 容器解复用: MP4 (av3a/dtsx), MKV (A_AV3A/A_DTS/UHD), TS (0xd5)     │
│   ├─ demux.c: FTOC 切换同步更新 avctx/codec_desc 并走正常清理/时序路径  │
│   ├─ av3a_parser: 基于 ff_combine_frame 的 AATF 同步与防伪同步分帧      │
│   ├─ av3a 解码器桩: 运行时 dlopen(RTLD_LOCAL) 加载 libavs3a.so          │
│   └─ dtsx_p2 解码器: /dev/shm/dtsx_bridge SHM 客户端 (快速失败与超时)   │
│                                                                        │
│  [Kodi 补丁: projects/Generic/patches/kodi/x86-fork/kodi-0650]          │
│   ├─ VideoPlayer 路由: DVDDemuxFFmpeg / AudioSinkAE / VideoPlayerAudio │
│   ├─ ActiveAE 接入: CAEEncoderDTSX + 缓冲池 + 与 ac3transcode 互斥逻辑  │
│   ├─ 内置 DtsxShmProtocol.h: 纯协议定义 (ABI v2, 定宽字段与大小断言)   │
│   └─ AEDTSXTranscodePolicy: 仅策略判定/校验/声道映射 (无主界面侵入)    │
│      通过 CAddonMgr 读插件 6 开关；插件缺失或库无效一律 fail-closed     │
└───────────────────────────────────┬────────────────────────────────────┘
                                    │ POSIX SHM (/dev/shm) + dlopen()
                                    ▼
┌────────────────────────────────────────────────────────────────────────┐
│ 独立插件包: service.multimedia.dtsx-bridge.zip                         │
│ 安装路径: /storage/.kodi/addons/service.multimedia.dtsx-bridge/        │
│                                                                        │
│  ├─ bin/qemu-aarch64       : x86_64 静态裁剪版用户态模拟器             │
│  ├─ bin/dtsx-bridge-start  : busybox sh 启动脚本 (使用 qemu -E 隔离环境)│
│  ├─ lib/libavs3a.so        : Audio Vivid 3D 解码与渲染库               │
│  ├─ share/avs3a/model.bin  : Audio Vivid 神经网络参数模型              │
│  ├─ arm64/bin/dtsx_worker64: 64位 ARM64 SHM Worker 进程                │
│  ├─ arm64/lib/*            : 独立构建的 AArch64 glibc 基础库           │
│  ├─ arm64/lib/liblog.so    : 仅含 Bionic 日志符号的兼容垫片            │
│  ├─ system.d/*.service     : 由 service-addon-wrapper 自动托管的单元   │
│  ├─ resources/settings.xml : 6 个 DTS:X 重编码开关 (默认全关, #32000+) │
│  ├─ resources/language/*   : 插件设置中英文文案 (zh_cn / en_gb)        │
│  └─ addon.xml / default.py : Kodi 插件声明与占位服务入口               │
└───────────────────────────────────┬────────────────────────────────────┘
                                    │ dlopen (RTLD_LOCAL)
                                    ▼
     用户自行提取的库: /storage/.config/dtsx/libHwAudio_dtsx.so
```

---

## 3. 详细实施规范：主系统仓库 (Phase 1)

### 3.1. 移除对外部包的强绑定与主机构建保护
1. **`packages/mediacenter/kodi/package.mk`**：
   - 确保 `PKG_DEPENDS_TARGET` 中**不包含** `dtsx-bridge`。
2. **`packages/multimedia/ffmpeg/package.mk`**：
   - 确保 `PKG_DEPENDS_TARGET` 中**不包含** `libavs3a`。
   - 保持原有的 `--enable-libdavs2 --enable-libuavs3d` 配置不变，不增加 `--enable-libavs3a`。
   - **主机工具链保护**：`configure_host()` 会为 `hades-check` 构建 `--disable-everything --enable-static` 的 `ffmpeg:host`（共享 `post_patch` 复制的源码树）。FFmpeg 补丁中所有新增的解码器/解析器/符号引用必须受 `CONFIG_*` 编译开关（`#if CONFIG_AV3A_DECODER` 等）保护，不得在 `--disable-everything --enable-static` 下引入未定义引用或 `dlopen` 依赖。

### 3.2. FFmpeg 客户端补丁重构 (`z-fork-01-av3a-dtsx-bridge-client.patch`)
在 `projects/Generic/patches/ffmpeg/x86/` 下新增补丁（使用 `z-fork-01-` 前缀确保字典序严格排在上游 `ffmpeg-998x`/`999x` 之后）。

#### A. 编解码器 ID、注册与容器解复用覆盖清单
补丁需完整覆盖以下文件（而不仅限于解码器桩）：
1. **Codec ID 与构建注册**：
   - `libavcodec/codec_id.h`、`libavcodec/codec_desc.c`：新增 `AV_CODEC_ID_AV3A` 与 `AV_CODEC_ID_DTSX_P2` 及其描述符。
   - `libavcodec/allcodecs.c`、`libavcodec/parsers.c`、`libavcodec/Makefile`：注册 `ff_av3a_decoder`、`ff_av3a_parser`、`ff_dtsx_p2_decoder`（并确保在 `ffmpeg:host` 的 `--disable-everything` 配置下不参与编译）。
2. **容器解复用**：
   - `libavformat/mov.c`（及 `isom_tags.c` 若适用）：识别 MP4 `av3a` 与 `dtsx` sample entry。
   - `libavformat/matroskadec.c`：识别 MKV `A_AV3A` 与 `A_DTS/UHD`。
   - `libavformat/mpegts.c`：识别 TS stream type `0xd5` 及相关描述符。

#### B. 修复 `libavformat/demux.c` 中的 FTOC 切换与清理/时序 Bug
在 `parse_packet()`（参考 `ffmpeg-9.1/libavformat/demux.c`）中检测到 DTS 流的 FTOC 同步头（`0x40411BF2u` 或 `0x71C442E8u`）时：
- **禁止**直接 `return 1;` 绕开函数末尾 `fail:` 清理标签——否则当 `pkt` 带有 `AV_PKT_DATA_NEW_EXTRADATA`（`sd`）时，`sti->avctx->extradata` 不会被还原为旧指针而造成悬空指针风险。
- **必须**同步更新 `st->codecpar->codec_id`、`sti->avctx->codec_id` 与 `sti->codec_desc`（`avcodec_descriptor_get(AV_CODEC_ID_DTSX_P2)`），避免被 `read_frame_internal` 第 1601 行的 `st->codecpar->codec_id = sti->avctx->codec_id` 覆写回退。
- **必须**对透传的首包执行 `compute_pkt_fields(s, st, NULL, pkt, AV_NOPTS_VALUE, AV_NOPTS_VALUE)` 再入队 `fci->parse_queue`，防止首包缺失 `duration`、`cur_dts` 与关键帧标志。
- **MPEG-TS 分帧注意**：仅在确认容器包已按帧完整切分（如 MP4/MKV）或切换后由专有机制处理 PES 拼接时才置 `sti->need_parsing = AVSTREAM_PARSE_NONE`；若 TS 流存在跨 PES 分包，需保留或切换对应帧切分逻辑。

参考修复结构（位于 `parse_packet()` 校验 `sd` 之后、`while` 循环之前）：
```c
if (!flush && st->codecpar->codec_id == AV_CODEC_ID_DTS && size >= 4) {
    uint32_t sync_be = AV_RB32(data);
    if (sync_be == 0x40411BF2u || sync_be == 0x71C442E8u) {
        st->codecpar->codec_id = AV_CODEC_ID_DTSX_P2;
        sti->avctx->codec_id   = AV_CODEC_ID_DTSX_P2;
        sti->codec_desc        = avcodec_descriptor_get(AV_CODEC_ID_DTSX_P2);
        sti->need_parsing      = AVSTREAM_PARSE_NONE;
        av_parser_close(sti->parser);
        sti->parser            = NULL;
        compute_pkt_fields(s, st, NULL, pkt, AV_NOPTS_VALUE, AV_NOPTS_VALUE);
        ret = ff_packet_list_put(&fci->parse_queue, pkt, NULL, 0);
        goto fail; /* 保证还原 sd->extradata 并安全退出，ret==0 时由 read_frame_internal 从 parse_queue 取包 */
    }
}
```

#### C. 完善 `libavcodec/av3a_parser.c` 分帧逻辑
必须引入 `ParseContext` 并调用 `ff_combine_frame()`：
- 检索 `0xFFF` 同步字且后续 4 位等于 `0x2`（`codec_id == 2`）。
- 帧长计算须使用 64 位整数防溢出并校验采样率 `fs > 0` 与比特率有效范围：
  ```c
  frame_bytes = hdr_bytes + (int)(((uint64_t)total_br * 1024 / fs - hdr_bits + 7) / 8);
  ```
  其中 `total_br` 单位明确为 bps；需限制 `frame_bytes` 处于合理区间，并在存在下一帧数据时二次校验下一帧同步头（防止码流载荷中偶现 `0xFFF2` 引起伪同步丢帧）。
- 将累积缓冲区送入 `ff_combine_frame(&s->pc, next, poutbuf, poutbuf_size)`，保证跨 PES 包或非严格对齐时切帧正确。

#### D. Audio Vivid 运行时动态加载桩 (`libavcodec/av3a_dlopen_dec.c`)
- 定义函数指针结构体映射 `avs3a_dec_api.h` 的 5 个核心符号：
  - `avs3a_decoder_create`
  - `avs3a_probe_frame_header`
  - `avs3a_decoder_decode_frame`
  - `avs3a_decoder_flush`
  - `avs3a_decoder_destroy`
- 在 `decode_init` 时使用 `dlopen(..., RTLD_LOCAL | RTLD_NOW)` 按顺序查找并加载：
  1. `/storage/.kodi/addons/service.multimedia.dtsx-bridge/lib/libavs3a.so`
  2. `/storage/.config/avs3a/libavs3a.so`
- 模型路径同样支持按插件目录 `share/avs3a/model.bin` 与 `/storage/.config/avs3a/model.bin` 顺序探测。
- 必须实现 `flush`（调用 `avs3a_decoder_flush` 防止 Seek 爆音）与 `decode_close`（调用 `avs3a_decoder_destroy` 并关闭句柄释放资源）。
- 若 `dlopen` 或符号解析失败，打印清晰的 `AV_LOG_WARNING` 日志并返回 `AVERROR(ENOSYS)`。

#### E. DTS:X Profile 2 快速失败与非阻塞退避 (`libavcodec/dtsx_p2_dec.c`)
- **禁止在未部署插件时返回 `AVERROR(EAGAIN)`**：在 FFmpeg `avcodec_send_packet`/`avcodec_receive_frame` 模型中，`EAGAIN` 语义是“输出队列满或需重试同一 packet”，持续返回 `EAGAIN` 会导致上层 `CDVDAudioCodecFFmpeg` 卡死或空转重试。
- 在 `decode_init()` 阶段即探测 `/dev/shm/dtsx_bridge` 的存在性与 SHM 魔数/版本/服务存活状态：
  - 若不可用，在私有/静态状态记录 `last_probe_time`（冷却期 5 秒内抑制重复日志刷屏），`decode_init()` **立即返回 `AVERROR(ENOSYS)`**，让播放器干净回退/报错而完全不进入解码循环，严禁循环 `usleep` 阻塞 1 秒。
- 若解码过程中发生 SHM 超时（例如 worker 崩溃），在有界超时后返回致命错误（`AVERROR(EIO)` / `AVERROR_EXIT`）并触发重连探测，避免播放器主音频线程卡死。

---

### 3.3. Kodi 客户端协议、播放器路由与插件设置读取重构 (`kodi-0650`)
在 `projects/Generic/patches/kodi/x86-fork/` 下以单功能单补丁形式维护 `kodi-0650-audioengine-dtsx-av3a-bridge.patch`（同步更新 [agent-upstream-sync.md](../agent-upstream-sync.md) §2.2 的号段表）。主仓库不新增任何 UI 设置或字符串；6 个开关与双语文案统一由插件 `resources/settings.xml` / `resources/language/.../strings.po` 承载。

1. **协议头解耦 (`xbmc/cores/AudioEngine/Encoders/DtsxShmProtocol.h`)**：
   - 内置原 `dtsx_shm.h` 的纯 C/C++ 结构体定义，**全部使用定宽整型（`uint32_t` / `int32_t` / `uint64_t`）并显式对齐填充**（消除 x86_64 与 AArch64 布局差异风险）。
   - 同时包含 `static_assert(sizeof(DtsxBridgeShm) == 324032)` 与关键字段 `offsetof` 静态断言（与插件端 `dtsx_shm.h` 的 `_Static_assert` 双向对齐）。
   - 协议头应包含 `magic`、`abi_version`、请求序号/代次与心跳/状态时间戳，支持服务重启或异常退出后的状态识别与有界超时恢复。

2. **VideoPlayer 编解码路由与直通优先级**：
   - 补充 `DVDDemuxFFmpeg`、`CDVDAudioCodecFFmpeg`、`CVideoPlayerAudio` 与 `CAudioSinkAE::GetPassthroughStreamType` 对 `AV_CODEC_ID_AV3A` / `AV_CODEC_ID_DTSX_P2` 的支持路径：
     - 标准 `AV_CODEC_ID_DTS`（包含 `DTS`、`DTS-HD HRA`、`DTS-HD MA` 与上游 Hades 的 `CDTSFirstFrame`）及 `AV_CODEC_ID_TRUEHD` 在直通能力满足时，**始终优先走原生 Passthrough**，不得被 DTS:X 重编码开关劫持（满足 TC-05）。
     - AV3A 与 DTS:X P2 经 FFmpeg 软解/桥接解码为多声道 PCM 后进入 `ActiveAE`，仅在命中用户开启的重编码分类开关且输出支持 DTS-HD MA 直通时才送入重编码路径。

3. **`ActiveAE` 与 `CAEEncoderDTSX` 接入**：
   - 新增 `xbmc/cores/AudioEngine/Encoders/CAEEncoderDTSX.{h,cpp}` 并在 `xbmc/cores/AudioEngine/CMakeLists.txt` 注册。
   - 在 `ActiveAE.cpp` 中明确重编码器选择优先级（`CAEEncoderDTSX` 与现有 `CAEEncoderFFmpeg` 的 `ac3transcode` / 上游 Hades `dolbyForDisplay` 开关的共存与优先级规则）、`m_encoderBuffers` 的 `AE_FMT_RAW` / DTS-HD 封装配置（复用 `CAEBitstreamPacker`），以及当 SHM 编码器初始化失败时安全回退到多声道/立体声 PCM（fail-closed）的逻辑。

4. **插件设置读取与策略判定 (`AEDTSXTranscodePolicy` / `ActiveAE`)**：
   - **开关与文案归属插件**：6 个精细分类开关（`dtsx_av3a`、`dtsx_p2`、`dtsx_multichannel`、`dtsx_stereo`、`dtsx_from_dolby`、`dtsx_from_dts`）与全部本地化文案由插件 `service.multimedia.dtsx-bridge` 的 `resources/settings.xml` 与 `resources/language/resource.language.{en_gb,zh_cn}/strings.po`（插件号段 `#32000+`）承载，默认全部为 `false`。主仓库的 `system/settings/settings.xml`、`addons/resource.language.en_gb/resources/strings.po`、`xbmc/settings/Settings.h`、`xbmc/settings/DisplaySettings.cpp`、`xbmc/settings/dialogs/GUIDialogSettingsBase.cpp` 均不再新增 DTS:X 开关或字符串。
   - **通过 `CAddonMgr` 读取**：`ActiveAE` 使用 `CServiceBroker::GetAddonMgr().GetAddon("service.multimedia.dtsx-bridge", addon, ADDON::OnlyEnabled::CHOICE_YES)` 确认插件已安装且处于启用状态，再调用 `addon->GetSettingBool(key)` 读取 6 个开关；插件未安装或已禁用时全部视作 `false`。`CActiveAESettings` 保留原有 `OnSettingChanged`，不再重写 `OnSettingChanging`、不注册 6 个系统设置回调、不弹模态框/Toast；改为订阅 `CServiceBroker::GetAddonMgr().Events()` 的 `AddonEvents::Enabled` / `Disabled` / `ReInstalled` / `UnInstalled` 事件，命中 `service.multimedia.dtsx-bridge` 时触发 `m_audioEngine.OnSettingsChange()`。
   - **线程安全与刷新时机**：`ActiveAE` 在 `MakeStream` / `Configure` / `LoadSettings` 时同步刷新 6 个开关与 `ValidateLibrary()` 状态；插件设置读取与库校验由独立刷新互斥量串行化，状态值仅在短锁内拷贝给 `ApplySettingsToFormat`。`ValidateLibrary("/storage/.config/dtsx/libHwAudio_dtsx.so")` 仅在至少一个开关开启时执行，并按文件 `dev`/`ino`/`size`/`mtime` 缓存结果，避免在音频引擎线程重复 ELF I/O。
   - **fail-closed 与精简策略**：插件缺失/禁用、库无效或校验失败时 `libraryReady=false`；编码器初始化或 flush 重初始化失败时立即标记不可用并安全回退 PCM，递归 `Configure` 不重新刷新以免死循环。`AEDTSXTranscodePolicy` 仅保留 `ShouldTranscodeToDTSX`、`ValidateLibrary`、`MapChannelsToDTSXPlanes` 与分类/声道映射，移除 `OnSettingChanging` 两级门禁、`IsTranscodeToggleSetting`、`IsBridgeAddonInstalled`、`LibraryErrorStringId` 及系统字符串 ID 常量（`#64092`–`#64096`）。

5. **回归测试接入**：
   - 将 `tools/regress/fork/dtsx_transcode_policy_test.cpp`（建议同时覆盖 `DtsxShmProtocol.h` 结构体大小/偏移断言）接入 `tools/regress/fork/run-fork-tests.sh` 中 `if [ -n "$KODI_DIR" ]` 分支的 `avtelemetry_test` 之后运行。

---

## 4. 详细实施规范：独立插件仓库 (Phase 2)

插件工程应建立为独立仓库（例如 `service.multimedia.dtsx-bridge`），打出的 zip 包顶层目录必须为 `service.multimedia.dtsx-bridge/`。

### 4.1. 插件清单 (`addon.xml`) 与占位脚本 (`default.py`)
```xml
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<addon id="service.multimedia.dtsx-bridge"
       name="DTS:X &amp; Audio Vivid Transcode Bridge"
       version="1.0.0"
       provider-name="Hades Community">
  <requires>
    <import addon="xbmc.python" version="3.0.0"/>
  </requires>
  <extension point="xbmc.service" library="default.py"/>
  <extension point="xbmc.addon.metadata">
    <summary lang="zh_CN">DTS:X 与 Audio Vivid 用户态转译与重编码桥接服务</summary>
    <summary lang="en_GB">User-mode AArch64 QEMU runtime and bridge service for DTS:X and Audio Vivid</summary>
    <description lang="zh_CN">提供 Audio Vivid 3D 解码库与运行 64 位 ARM libHwAudio_dtsx.so 所需的用户态 QEMU 运行时环境。</description>
    <platform>linux-x86_64</platform>
  </extension>
</addon>
```
- **依赖修正**：LibreELEC Kodi 镜像内不存在 `os.libreelec.tv` 插件 ID，参照 `config/addon/xbmc.service.xml` 仅依赖 `xbmc.python` `3.0.0`（否则 Kodi 安装 zip 时会报依赖缺失）。
- **`default.py`**：插件根目录必须包含 `default.py` 占位文件（参考 `packages/addons/service/boblightd/source/default.py`，后台守护由 systemd 托管，脚本立即退出不常驻 Python 内存）。
- **插件设置页**：`resources/settings.xml` 承载 6 个 `boolean` 开关（key 与 `AEDTSXTranscodePolicy.h` 常量一致，全部默认 `false`；文案说明需 Kodi 主设置开启允许直通与 DTS-HD 支持且 `/storage/.config/dtsx/libHwAudio_dtsx.so` 有效）；`resources/language/resource.language.en_gb/strings.po` 与 `resources/language/resource.language.zh_cn/strings.po` 使用插件私有号段 `#32000+`，按标准 PO 格式（`msgctxt`/`msgid`/`msgstr` 间保留空行、无 NBSP）维护。

### 4.2. systemd 单元与启动脚本
根据 LibreELEC [service-addon-wrapper](../../packages/mediacenter/kodi/scripts/service-addon-wrapper) 规则：
- 单元文件命名必须严格为：`system.d/service.multimedia.dtsx-bridge.service`。
- `service-addon-wrapper` 会自动执行 `chmod +x ${ADDON_PATH}/bin/*`，但**不会递归**子目录（因此 `arm64/bin/*` 权限需在启动脚本内自举）。

#### `system.d/service.multimedia.dtsx-bridge.service`
```ini
[Unit]
Description=DTS:X & Audio Vivid Bridge Service
RequiresMountsFor=/storage
After=graphical.target

[Service]
Type=simple
ExecStart=/bin/sh /storage/.kodi/addons/service.multimedia.dtsx-bridge/bin/dtsx-bridge-start
ExecStopPost=/bin/rm -f /dev/shm/dtsx_bridge
Restart=on-failure
RestartSec=3

[Install]
WantedBy=kodi.target
```
> **说明**：LibreELEC 的 `/storage` 由 initramfs 在 systemd 启动前挂载，系统中不存在 `storage.mount` 单元，必须使用 `RequiresMountsFor=/storage`。当用户在系统运行中首次放入 `libHwAudio_dtsx.so` 后，需重启设备或执行 `systemctl restart service.multimedia.dtsx-bridge` 拉起后台 worker。

#### `bin/dtsx-bridge-start` (严格兼容 busybox sh)
```sh
#!/bin/sh
ADDON_DIR="/storage/.kodi/addons/service.multimedia.dtsx-bridge"
LIB_PATH="/storage/.config/dtsx/libHwAudio_dtsx.so"

mkdir -p /storage/.config/dtsx
chmod +x "${ADDON_DIR}/arm64/bin/dtsx_worker64" 2>/dev/null || true
chmod +x "${ADDON_DIR}/arm64/lib/ld-linux-aarch64.so.1" 2>/dev/null || true

# 未放置外部库时安静退出，不拉起 QEMU，保持零资源占用
if [ ! -f "${LIB_PATH}" ]; then
  echo "dtsx-bridge: ${LIB_PATH} not found. Service standby."
  exit 0
fi

# 仅通过 QEMU -E 向 guest 进程传递 LD_LIBRARY_PATH，避免污染宿主机动态链接环境
exec "${ADDON_DIR}/bin/qemu-aarch64" \
  -E "LD_LIBRARY_PATH=${ADDON_DIR}/arm64/lib" \
  -L "${ADDON_DIR}/arm64" \
  "${ADDON_DIR}/arm64/bin/dtsx_worker64" \
  "${LIB_PATH}"
```

### 4.3. 插件内 Worker 与 Shim 改造规范
1. **移除硬编码反规避代码**：
   - 彻底删除原 PR 中的 `unlock_efuse_in_ram` 函数。
2. **消灭自旋忙等锁与跨端死锁**：
   - 将 `bionic_shim.c` 中的 CAS 自旋锁替换为带 `sched_yield()` 的退避自旋，或使用 `pthread_once` / POSIX 信号量，避免在 QEMU TCG 线程调度中发生饥饿。
   - 在 worker 侧加上信号处理与有界等待，若客户端断开或超时，及时重置 SHM 会话状态。
3. **符号作用域隔离 (`liblog.so`)**：
   - `dtsx_worker64` 本身编译为干净的原生 ARM64 glibc 程序，不链接 `-llog`。
   - `liblog.so` 仅作为 Bionic 兼容垫片放置在 `${ADDON_DIR}/arm64/lib/` 下，仅供 `libHwAudio_dtsx.so` 通过自身的 `DT_NEEDED` 加载；`liblog.so` **只导出 Bionic 专有符号（如 `__android_log_*`），严禁导出或拦截任何 `pthread_*` / `libc` 标准符号**，避免污染 worker 进程的 glibc mutex 结构。

---

## 5. 验收标准与测试用例

| 编号 | 测试场景 | 预期表现 |
| :--- | :--- | :--- |
| **TC-01** | 主镜像纯净解包与编译 | 执行 `PROJECT=Generic ARCH=x86_64 ./scripts/clean ffmpeg kodi && PROJECT=Generic ARCH=x86_64 ./scripts/unpack ffmpeg kodi` 零 reject；`./scripts/build_mt ffmpeg:host ffmpeg:target kodi:target` 零外部 aarch64 工具链依赖通过；`./tools/pkgcheck` 与 `./tools/regress/fork/run-fork-tests.sh` 全部通过；升级包大小无膨胀。 |
| **TC-02** | 未安装插件状态 | 系统播放标准音轨、TrueHD、DTS-HD MA 正常；Kodi 主设置界面不出现任何 DTS:X 重编码开关；`CAddonMgr` 读取失败时 6 个开关全部视作 `false`，不进入重编码路径。 |
| **TC-03** | 仅安装插件（未放 `.so`） | 后台无常驻 QEMU 进程，零 CPU/内存占用；插件 `resources/settings.xml` 页面可显示 6 个开关，但 `ValidateLibrary` 失败使 `libraryReady=false`，开启开关也不进入重编码并保持 fail-closed 回退 PCM；系统可正常播放并解码 Audio Vivid（AV3A）音轨为 LPCM 多声道；播放 DTS:X P2 时直接快速失败不卡死播放器。 |
| **TC-04** | 放置有效 `libHwAudio_dtsx.so` | 重启设备或执行 `systemctl restart service.multimedia.dtsx-bridge` 后，`/dev/shm/dtsx_bridge` 建立；开启对应开关后，AV3A / DTS:X P2 音轨成功实时重编码为 DTS:X / DTS-HD MA 输出，功放点亮。 |
| **TC-05** | 原生源码直通优先级 | 开启重编码开关后，播放标准 DTS-HD MA / TrueHD 影片，仍优先走原生 Passthrough，不进入重编码路径。 |
| **TC-06** | 异常恢复与状态清理 | 播放中执行 Seek / 音轨切换或 `kill -9` 模拟 worker 异常退出：AudioEngine 有界超时后安全回退 PCM 不死锁；`ExecStopPost` 自动清理 `/dev/shm/dtsx_bridge`；systemd 自动拉起新 worker 后后续播放可恢复。 |
