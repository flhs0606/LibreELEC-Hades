# AVTelemetry 最优双轨视频分析架构实施指南（支持 DV P5 / P7 FEL / P8.1 / HDR10 / HLG / SDR）

> **目标读者**：负责将 Hades AVTelemetry 视频采样升级为「双轨分离 + 合成后平面裁剪采样 (`64×36`) + 全格式（含 DV Profile 5）大一统」架构的实施 Agent。  
> **适用仓库**：`LibreELEC-Hades`（`x86_64`：Intel N100/Core、AMD Ryzen/APU、NVIDIA）  
> **所属补丁槽位**：就地更新 `projects/Generic/patches/kodi/x86-fork/kodi-0850-avtelemetry-realtime-web-console.patch`（严禁新增 `fix-*` 补丁，严禁修改上游 `x86/` `x86-2/` `x86-3/`）。

---

## 1. 背景与要解决的问题

当前 `Hades-F1.3.2.5` 中的 AVTelemetry 在音频、系统监控与零开销空闲态方面已经成熟，但视频采样存在以下待根治的架构短板：

1. **TV-LED Source Transport（P5 / P7 FEL / P8.1）默认无实时直方图与色域**：  
   由于 `guiInPlace` / `drawnTiles` 导致 `GetPQTexture()` 非整帧，目前走纯 `DV-L1`（RPU Level 1 仅含 `min/avg/max` 三个数），无法显示 32 桶直方图与 BT.709 / DCI-P3 / BT.2020 色域占比。
2. **偶发切模式导致直方图/色域冻结污染**：  
   在 `AVTelemetryService.cpp` 的 `FeedVideoL0()` 中，当片源偶发一帧退回 Converted BT.2020 采出直方图后切回 `DV-L1`，旧逻辑保留了上帧 `histogram` 和 `bt709/p3/bt2020`，导致过时画面数据长期冻结显示并拉偏全片 `vm.bt709`。
3. **Profile 5（IPTPQc2）缺少成片级色彩解析**：  
   原先仅跳过 P5 基底层，未能利用 Hades CCM 001 合成器已经生成的重塑平面与 RPU 精确矩阵还原线性 BT.2020 RGB。
4. **HDR10 DTM / HDR10+ / HDR Vivid 走 `L0-*` 时彻底缺失直方图与色域**：  
   `FeedVideoL0(..., "L0-*")` 会置 `m_l0FedRecently = true`，导致 `NeedsVideoL1Sample()` 返回 `false`，屏蔽了一切像素级分布采样。
5. **普通路径（SDR / HDR10 / HLG / Converted DV）GPU 采样频率与像素数偏冗余**：  
   现有 `AVTelemetryVideoGL` 为 `128×72 × 4-tap = 36,864` 次纹理读/帧，且在运动播放时按 24~60 fps 全速提交。

---

## 2. 总体最优架构：双轨分离 + 定时隔离 + 合成平面裁剪采样

### 2.1 架构流程图

```mermaid
flowchart TD
    A["渲染帧到达 (RenderDVBridge / RenderPlainMapping / LinuxRendererGLES / DRMPRIMEGLES)"] --> B{"IsActive()?"}
    B -- "false (无 Web SSE 客户端)" --> Z["严格 0 开销直接返回"]
    B -- "true" --> R["PresentRenderImpl 顶部: HasPendingVideoGL()? -> CollectVideoGL() (16~41ms 极速回收)"]
    B -- "true" --> C["主轨 (Render 阶段, 每帧 0 额外 GPU, 按 PTS 去重)"]
    B -- "true" --> D["辅轨调度器 (DV 在 DVGpuTimerMark(false) 之后提交, 0 污染 gpuMs)"]

    C --> C1["Native DV: FeedVideoDoviL1() (当前帧 RPU L1+L5+scene_refresh_flag)"]
    C --> C2["HDR10 DTM / Vivid / HDR10+: FeedVideoL0() (复用 dvbridge_measure)"]
    C --> C3["无元数据普通片源: 由单轨像素结果完整填充主轨"]
    C1 & C2 --> M1["更新 vf.min/avg/max、波形、vm.frames (按 PTS 去重精确 24fps)"]

    D --> D0{"触发条件满足? (scene_refresh_flag / 宽阈值 / 1.2s兜底 + GPU余量门控)"}
    D0 -- "否" --> Z2["跳过本次 GPU 采样"]
    D0 -- "是" --> E["GPU 64×36 Pass (<0.08ms, L5 有效画幅 UV 裁剪, 省略多余 glFlush)"]

    E --> E1["Tier 1a: DV Source Transport -> r->planes[0/1] 或 identity P010 (1-tap 原值采样, 0 矩阵)"]
    E --> E2["Tier 1b: DV Converted / LL (整帧无 OSD 污染) -> GetPQTexture() (2D RGBA)"]
    E --> E3["Tier 2: HDR10 DTM / HLG / SDR / Direct非P5 -> YUV / OES (单轨保留 4-tap max, 辅轨 1-tap)"]

    E1 & E2 & E3 --> F["3 槽异步 PBO + GL Fence 回读 (RGBA16F 18~36 KB, 携带 epoch 防 Seek 串帧)"]
    F --> G["后台 CPU Worker 线程 (<0.03ms, 4096项 PQ LUT)"]
    G --> G1["Source DV: T'=ycc_forward*(raw-offset) -> T=PqLut(T') -> RGB_lin=(affine?T:lms_forward*T)"]
    G --> G2["普通 2D/YUV/OES: 既有 EOTF -> RGB_lin"]
    G1 & G2 --> H["校验 epoch -> 计算 32 桶直方图 / 真 P95·P99 / 暗部·高光% / max归一化色域"]
    H --> I{"是否为双轨辅轨 (auxOnly == true)?"}
    I -- "是" --> J["仅更新 m_auxDist + 合并分布字段; Timeline 走 RecordVideoDistribution (独立 vDistSamples)"]
    I -- "否" --> K["完整写入 vf 并同时记录主轨与分布统计"]
```

### 2.2 性能与统计精度预算对比

| 指标 | 旧实现 (`F1.3.2.5`) | 新双轨架构 |
| :--- | :--- | :--- |
| 单次采样纹理读次数 | `128×72 × 4-tap = 36,864` | **双轨辅轨 `64×36 × 1-tap = 2,304`（降 16×）**<br>**单轨普通路径 `64×36 × 4-tap = 9,216`（降 4×，保住高光 `max` 通道不漏检）** |
| PBO 异步回读数据量 | `147 KB / 次` (`RGBA32F`) | **`18 KB / 次`（`RGBA16F` + `HALF_FLOAT`）或 `36 KB / 次`（`FLOAT`），降 4~8×** |
| 触发频率 | 普通路径 24~60 fps；DV Source / L0 路径 0 fps | **辅轨：`scene_refresh_flag` 切镜头即触（防抖 250ms）+ 1.2s 兜底（余量 `< 5ms` 退避至 2.5s，`< 2ms` 跳过）**<br>**单轨普通路径：`200ms`（5 Hz，总 GPU 降 20~48×）** |
| PBO 回收延迟 | 仅在下次 `Submit` 时回收 | **每帧顶部 `HasPendingVideoGL()` 检查回收，固定 1 帧（16~41ms）返回** |
| DV 帧计时器污染 | 位于 `RenderDVBridge()` 计时窗口内 | **移至 `DVGpuTimerMark(false)` 之后、`SwapOutputBuffers()` 之前，0 污染 `gpuMs` / `CDVStepDown`** |
| 均摊 GPU 占比增量 | 普通 4K60 ~1–2% | **全格式 `< 0.05%`（辅轨单次 `< 0.08 ms`，均摊 `< 0.004 ms/帧`）** |
| CPU Worker 耗时 | `~0.25–0.4 ms`（6× `std::pow`/px） | **`< 0.03 ms`（4096 项静态 float PQ LUT，提速 >10×）** |
| 统计精度 | `128×72`（仅限非 Source DV、非 L0） | **2,304 个 L5 有效画幅均匀点（分布比例标准误 `~1.0%`，95% CI `±2.0%`）；含 FEL 残差 + 剔除 L5 黑边 + 支持 P5；单轨保住 4-tap 峰值；全片色域按独立 `vDistSamples` 分母零稀释** |

---

## 3. 核心数学与 Hades 管线对接规范（必须严格核对）

### 3.1 为什么 P5 / P7 FEL / P8.1 可以统一解码？

核对仓库内 Hades 现有实现：
* `tools/dvbridge/dvbridge_render.c:1412-1455`：Source Transport 的合成平面 `r->planes[0]`（Y/I，`GL_R16` 或 `GL_R32F`）与 `r->planes[1]`（CbCr/CtCp，`GL_RG16` 或 `GL_RG32F`）保存的已经是 **CCM 001 完成多项式/MMR 重塑并叠加 FEL 残差后的 12-bit 归一化浮点值 `[0.0, 1.0]`**（`value ≈ code / 4096.0`）。
* `tools/dvbridge/dvbridge_source.h:59-74` 与 `tools/dvbridge/dvbridge_source.c:201-223, 622, 683-689`：`r->source_params` 已经按帧算好了精确解码参数：
  * `ycc_forward[9]`（row-major 3×3）
  * `offset[3]`（归一化偏移，单位与 `code / 4096.0` 一致）
  * `lms_forward[9]`（row-major 3×3，`RGBtoLMS_2020^-1 · rgb_to_lms`）
  * `affine`（`1` = P7/P8 BT.2020 YCbCr；`0` = P5 IPT-PQ-c2 / 非仿射 ICtCp）

**CPU 端 5 行统一还原公式**（直接对应 `dvbridge_source.c:685-688`，省去 `pq_oetf`，直接得到线性 BT.2020 RGB）：

```cpp
// raw = (c0, c1, c2) sampled from composed planes in normalized [0, 1]
// Step 1: YCC/ICtCp -> T'
const float d0 = raw0 - offset[0];
const float d1 = raw1 - offset[1];
const float d2 = raw2 - offset[2];
const float tp0 = ycc_forward[0] * d0 + ycc_forward[1] * d1 + ycc_forward[2] * d2;
const float tp1 = ycc_forward[3] * d0 + ycc_forward[4] * d1 + ycc_forward[5] * d2;
const float tp2 = ycc_forward[6] * d0 + ycc_forward[7] * d1 + ycc_forward[8] * d2;

// Step 2: ST 2084 PQ EOTF -> linear T in nits [0, 10000] (via 4096-entry LUT)
const float t0 = PqToNitsFast(Clamp01(tp0));
const float t1 = PqToNitsFast(Clamp01(tp1));
const float t2 = PqToNitsFast(Clamp01(tp2));

// Step 3: linear BT.2020 RGB in nits
float rNits, gNits, bNits;
if (affine != 0)
{
  // Profiles 7 & 8: T is already linear BT.2020 RGB in nits
  rNits = t0;
  gNits = t1;
  bNits = t2;
}
else
{
  // Profile 5 (IPT-PQ-c2 / ICtCp): apply RGBtoLMS_2020^-1 * rgb_to_lms
  // Note: linear transform commutes with the 10000.0 nits scale factor
  rNits = std::max(0.0f, lms_forward[0] * t0 + lms_forward[1] * t1 + lms_forward[2] * t2);
  gNits = std::max(0.0f, lms_forward[3] * t0 + lms_forward[4] * t1 + lms_forward[5] * t2);
  bNits = std::max(0.0f, lms_forward[6] * t0 + lms_forward[7] * t1 + lms_forward[8] * t2);
}
```

### 3.2 必须规避的 6 个 Hades 底层陷阱（已逐行核实代码）

1. **`r->identity_taken == true` 仅限 2-plane P010**（见 `dvbridge_render.c:1564-1600, 1773, 1787-1806`）：  
   当 RPU 重塑为恒等映射且无 FEL 残差时，Hades 跳过 `pl_render_image`，**不会写入 `r->planes[0/1]`**。经核对 `identity_planes()` 严格检查 `source->num_planes == 2 && sample_depth == 16 && color_depth == 10 && bit_shift == 6`（**只可能是 2-plane MSB 对齐 P010，绝不会是 3-plane 软解**）。  
   * **正确处理**：`identity_taken == true` 时调用方直接使用输入 `layer.planes[0/1].texture`（`nPlanes = 2`, `texScale = 1.0f`），无需冗余的 3-plane 软解分支。
2. **`early_mask` / L5 黑边坐标空间陷阱**（见 `dvbridge_render.c:1762-1771` & `dvbridge_core.h:26-49`）：  
   * 开启 `early_mask` 时，CCM 001 不写入黑边行到 `r->planes[0/1]`，黑边行可能是未初始化/旧帧垃圾。  
   * **关键坐标差异**：`dvbridge_active_area(r->pending, margins)` 返回的 `margins[4]` 位于 **3840×2160 输出光栅坐标系**，而 `r->planes[0/1]` 位于 **`r->geometry.source_width × r->geometry.source_height` 源坐标系**（1080p 上采样、zoom `view[4]`、letterbox 偏移时二者不同），且 `r->planes` 为 **top-left 原点**（第 0 行在顶部，`v0 ← margins[2]`，`v1 ← 2160 - margins[3]`，采样时**不要翻转 Y**）。  
   * 必须按 §4.1 给出的精确映射公式转换，并在源像素空间向内收缩 `2.0f / sw`、`2.0f / sh`（确保 4:2:0 色度平面也向内缩 1 texel）。
3. **DV GPU 计时器窗口与 `glFlush()` 污染陷阱**（见 `WinSystemGbmGLESContext.cpp:9730` & `724`）：  
   `DVGpuTimerMark(true)` 在 `RenderDVBridge()` 的 `PrepareHardware()` 前开启，直到 `PresentRenderImpl()` 的 `Pack()` 之后（第 724 行）才 `DVGpuTimerMark(false)`。Hades 自身的 `VerifyKeep()` 也明确放在第 724 行之后。  
   * **正确处理**：**严禁在 `RenderDVBridge()` 内执行任何遥测 GPU 绘制或 `glFlush()`！** `RenderDVBridge()` 只执行零 GPU 主轨与记录轻量待采描述符 `m_dvTelemetryPending`，真正的辅轨 GPU Pass 延后到 `PresentRenderImpl` 中 **`DVGpuTimerMark(false)` 之后、`SwapOutputBuffers()` 之前** 执行，并省略 `glFlush()` 让 `eglSwapBuffers()` 统一批量提交命令缓冲——做到对 `hades.dv.gpu`、`prepareMs`、`CDVStepDown`、`CDVGuiLevel` 和 `DVAhead` **严格零污染**。
4. **`CollectVideoGL()` 回收时机陷阱**（见 `AVTelemetryService.cpp:542-570`）：  
   旧代码仅在 `SubmitVideoGL*()` 时顺带回收 PBO。若辅轨节流到 `1.2~2.5s`，切镜头提交的 PBO 会滞留 **1.2~2.5 秒** 直到下次提交才被读回，暂停时甚至永不回收。  
   * **正确处理**：在 `PresentRenderImpl` 顶部（`m_dvRepeat` 早退之前）每帧检查 `if (telemetry.IsActive() && telemetry.HasPendingVideoGL()) telemetry.CollectVideoGL();`（无在途 PBO 时 0 GL 调用，有在途 PBO 时下一帧 16~41ms 立即回收）。
5. **`o.a` 通道语义与原始 YCC/ICtCp 黑边检测陷阱**（见 `AVTelemetryMath.cpp:274, 357-358, 389`）：  
   `AVTelemetryMath.cpp` 将 `rgba[3]`（alpha）解释为 block 峰值信号（`sa >= 0` 时计算 `PqToNits(sa)` 参与 `maxNits` / `highlightPct` / `rowActive()`）。  
   * 若 Shader 输出 `o = vec4(rgb, 1.0)`，会导致每像素 `pxPeakNits = 10000 nits`、`highlightPct = 100%` 且黑边检测彻底失效！  
   * `PROG_RAW_PLANES` 输出的是原始 YCbCr/ICtCp（静音 Cb/Cr ≈ 0.5），绝不能走 raw 域 `rowActive()`；必须输出 `o = vec4(c0, c1, c2, -1.0)`，在线性 BT.2020 亮度算出后，若 `l5Cropped == false`（很多流媒体 DV 压制带硬黑边但 L5=0），再做一次基于 `luma` 的黑边裁剪。
6. **`r->ipt == true` 矩阵选择 & GL Sampler 状态陷阱**（见 `dvbridge_render.c:1839-1845, 1091-1107`）：  
   * 开启 P7/P8 转 IPT 隧道输出时，`r->planes[0/1]` 仍处于 `dvbridge_source_to_ipt()` 之前的合成器空间，解码矩阵必须始终取 **`r->source_params`**，绝不能取 `r->ipt_params`。  
   * `r->planes[0/1]` 是无 mipmap 的 `pl_tex`（`GL_R16`/`GL_RG16` 或 `GL_R32F`/`GL_RG32F`），采样时必须在单元 0/1/2 显式绑定 `GL_NEAREST + GL_CLAMP_TO_EDGE` 的 `m_nearestSampler`（`SavedGLState` 已保存恢复 `GL_SAMPLER_BINDING`）。

---

## 4. 逐文件实施清单

> 所有修改均落在 Kodi 源码树中，最终通过单补丁 `projects/Generic/patches/kodi/x86-fork/kodi-0850-avtelemetry-realtime-web-console.patch` 持久化，并用 `tools/regress/fork/avtelemetry_test.cpp` 覆盖单测。

### 4.1 `tools/dvbridge/dvbridge_render.h` & `tools/dvbridge/dvbridge_render.c`
新增只读查询结构与函数（不修改任何现有渲染逻辑、零性能影响）：

```c
struct dvbridge_telemetry_source {
    unsigned planes[2];     /* unwrapped r->planes[0..1] when !identity_taken */
    bool identity_taken;    /* true -> caller uses input layer.planes[0..1] (always 2-plane P010) */
    bool l5_cropped;        /* true -> uv_rect already cropped non-zero active-area bars */
    float uv_rect[4];       /* active picture UV crop [u0, v0, u1, v1] inside source planes (top-left origin) */
    float ycc_forward[9];
    float offset[3];
    float lms_forward[9];
    int affine;
};

bool dvbridge_render_telemetry_source(const struct dvbridge_renderer *renderer,
                                      struct dvbridge_telemetry_source *out);
```

实现要点（**必须严格按此坐标映射实现，防止光栅/源坐标系混用**）：
```c
bool dvbridge_render_telemetry_source(const struct dvbridge_renderer *r,
                                      struct dvbridge_telemetry_source *out)
{
    if (!r || !r->ready || !r->source || !out)
        return false;
    memset(out, 0, sizeof(*out));
    out->identity_taken = r->identity_taken;
    if (!r->identity_taken) {
        if (!r->planes[0] || !r->planes[1])
            return false;
        out->planes[0] = pl_opengl_unwrap(r->gpu, r->planes[0], NULL, NULL, NULL);
        out->planes[1] = pl_opengl_unwrap(r->gpu, r->planes[1], NULL, NULL, NULL);
        if (!out->planes[0] || !out->planes[1])
            return false;
    }
    memcpy(out->ycc_forward, r->source_params.ycc_forward, sizeof(out->ycc_forward));
    memcpy(out->offset, r->source_params.offset, sizeof(out->offset));
    memcpy(out->lms_forward, r->source_params.lms_forward, sizeof(out->lms_forward));
    out->affine = r->source_params.affine;

    /* Default full-frame UV rect */
    out->uv_rect[0] = 0.0f; out->uv_rect[1] = 0.0f;
    out->uv_rect[2] = 1.0f; out->uv_rect[3] = 1.0f;

    unsigned margins[4];
    const struct dvbridge_geometry *g = &r->geometry;
    if (r->pending && dvbridge_active_area(r->pending, margins) &&
        g->source_width > 4 && g->source_height > 4 && g->width > 0 && g->height > 0) {
        float view[4];
        dvbridge_geometry_view(g, view); /* [vx0, vy0, vx1, vy1] in source luma samples */
        const float rx0 = fmaxf((float)g->x, (float)margins[0]);
        const float ry0 = fmaxf((float)g->y, (float)margins[2]);
        const float rx1 = fminf((float)(g->x + g->width), 3840.0f - (float)margins[1]);
        const float ry1 = fminf((float)(g->y + g->height), 2160.0f - (float)margins[3]);
        if (rx1 > rx0 && ry1 > ry0) {
            const float vw = view[2] - view[0];
            const float vh = view[3] - view[1];
            const float sx0 = view[0] + (rx0 - (float)g->x) / (float)g->width * vw;
            const float sy0 = view[1] + (ry0 - (float)g->y) / (float)g->height * vh;
            const float sx1 = view[0] + (rx1 - (float)g->x) / (float)g->width * vw;
            const float sy1 = view[1] + (ry1 - (float)g->y) / (float)g->height * vh;
            /* 2 luma px (= 1 chroma texel) inward guard avoids early_mask boundary bleed */
            const float padX = 2.0f / (float)g->source_width;
            const float padY = 2.0f / (float)g->source_height;
            float u0 = fmaxf(0.0f, sx0 / (float)g->source_width + padX);
            float v0 = fmaxf(0.0f, sy0 / (float)g->source_height + padY);
            float u1 = fminf(1.0f, sx1 / (float)g->source_width - padX);
            float v1 = fminf(1.0f, sy1 / (float)g->source_height - padY);
            if (u1 > u0 + 0.05f && v1 > v0 + 0.05f) {
                out->uv_rect[0] = u0;
                out->uv_rect[1] = v0;
                out->uv_rect[2] = u1;
                out->uv_rect[3] = v1;
                out->l5_cropped = (margins[0] > 0 || margins[1] > 0 ||
                                   margins[2] > 0 || margins[3] > 0);
            }
        }
    }
    return true;
}
```

### 4.2 `xbmc/cores/VideoPlayer/VideoRenderers/DVBridgeGLES.h` & `.cpp`
1. 新增薄封装：
```cpp
bool CDVBridgeGLES::GetSourceTelemetryView(dvbridge_telemetry_source& out) const
{
  return m_prepared && m_renderer && dvbridge_render_telemetry_source(m_renderer, &out);
}
```
2. **修复 `HasWholePQTexture()`（`DVBridgeGLES.cpp:1750-1754`）**：  
   经核对 `dvbridge_render.c:2424`，Low-Latency 模式没有瓦片，`GuiInPlace()` 时 `GetPQTexture()` 依然是完整的纯净 PQ 画面（且 GUI 由 Packer 实时折叠，尚未污染 `GetPQTexture()`）。因此改为仅在 Source Transport 下拒绝：
```cpp
bool CDVBridgeGLES::HasWholePQTexture() const
{
  return Composable() && m_renderer && !dvbridge_render_source(m_renderer, nullptr) &&
         GetPQTexture() != 0;
}
```

### 4.3 `xbmc/utils/avtelemetry/AVTelemetryTypes.h`
1. 新增源平面解码元数据：
```cpp
struct DoviSourceColorParams
{
  bool active = false;
  std::array<float, 9> yccForward{};
  std::array<float, 3> offset{};
  std::array<float, 9> lmsForward{};
  bool affine = true;
};
```
2. `VideoFrameMetrics` 新增：
   * `bool hasPixelStats = false;`（明确区分是否已有真实直方图/色域/P95/P99，替代前端靠 `hist.some()` 猜测）
   * `std::string pixelSource;`（如 `"DV-CCM"` / `"DV-PQ"` / `"YUV"` / `"OES"`）
3. **`TimelineBucket` 新增独立分布分母与真 P99 字段**（防止全片色域与暗部/高光被主轨 24fps 稀释）：
   * `uint32_t vDistSamples = 0;`（仅由真实像素分析递增，与主轨 `vSamples` 解耦）
   * `float vRealP99MaxNits = 0.0f;`（仅由真实像素 `p99Nits` 更新，不被 L0 的 88% 估算值污染）

### 4.4 `xbmc/utils/avtelemetry/AVTelemetryVideoGL.h` & `.cpp`
1. **统一 `64 × 36` FBO，区分「单轨保高光 4-tap」与「双轨辅轨极速 1-tap」**：
   * `static constexpr int kWidth = 64;`, `static constexpr int kHeight = 36;`
   * `kFrag2dSrc`、`kFragOesSrc`、`kFragYuvSrc` 新增 `uniform vec4 uUvRect;`（默认 `[0,0,1,1]`）与 `uniform int uAuxOneTap;`：
     * 当 `uAuxOneTap != 0`（双轨辅轨，主轨已有精确 L1/L0 `min/avg/max`）：单次 `texture(uTex0, uv)`，输出 `o = vec4(rgb, max(rgb.r, max(rgb.g, rgb.b)))`（**绝不输出 `1.0` 到 alpha**！）；
     * 当 `uAuxOneTap == 0`（单轨普通路径，5Hz）：保留 2×2 4-tap（`d = vec2(1.0 / 128.0, 1.0 / 72.0)`，仅 `9,216` 读/次，比旧版降 4×，再叠加 5Hz 节流总 GPU 降 20~48×），保持 `o = vec4(avgRgb, mx)`，防止小面积高光 `maxNits` / `highlightPct` 漏检。
2. **新增 `PROG_RAW_PLANES` 着色器与 `SubmitRawPlanes()`**（DV Source Transport 专用，GPU 0 矩阵运算）：
   ```glsl
   #version 300 es
   precision highp float;
   uniform sampler2D uTex0;
   uniform sampler2D uTexU;
   uniform sampler2D uTexV;
   uniform int uPlanes;
   uniform float uScale;
   uniform vec4 uUvRect;
   in vec2 vUv;
   out vec4 o;
   void main() {
     vec2 uv = mix(uUvRect.xy, uUvRect.zw, vUv);
     float c0 = clamp(texture(uTex0, uv).r * uScale, 0.0, 1.0);
     float c1, c2;
     if (uPlanes == 3) {
       c1 = clamp(texture(uTexU, uv).r * uScale, 0.0, 1.0);
       c2 = clamp(texture(uTexV, uv).r * uScale, 0.0, 1.0);
     } else {
       vec2 uvS = clamp(texture(uTexU, uv).rg * uScale, 0.0, 1.0);
       c1 = uvS.x;
       c2 = uvS.y;
     }
     o = vec4(c0, c1, c2, -1.0);
   }
   ```
   * 绑定单元 0/1/2 时统一 `glBindSampler(0..2, m_nearestSampler)`。
   * 将 `DoviSourceColorParams`、`bool auxOnly`、`bool l5Cropped`、`std::string pixelSource`、`uint64_t epoch` 存入 `Slot` -> `FrameJob`。
3. **FBO / PBO 格式优先级升级（`GL_RGBA16F` 优先，防 `GL_RGBA8` 破坏 12-bit 原码）**：
   * `EnsureInit()` 按序尝试：`GL_RGBA16F` → `GL_RGBA32F` → `GL_RGBA8`；
   * 若 FBO 为 `GL_RGBA16F`，进一步探测 `GL_IMPLEMENTATION_COLOR_READ_FORMAT == GL_RGBA && GL_IMPLEMENTATION_COLOR_READ_TYPE == GL_HALF_FLOAT`（并用 1×1 `glReadPixels` 校验 `GL_NO_ERROR`）：支持则 PBO 用 `GL_HALF_FLOAT`（**仅 18 KB**，CPU 解包 fp16→fp32）；不支持则 `glReadPixels` 仍用 GLES 3.0 标准保证有效的 `GL_FLOAT`（36 KB，仍享受 16F FBO 写入减半）。
   * 若驱动最终回退到 `GL_RGBA8`（`!m_useFloat`），`SubmitRawPlanes()` 直接返回 `false` 拒绝采样，避免 8-bit 量化毁掉 12-bit PQ/IPT 暗部与色域精度。
4. **零开销挂起检测、延迟 Flush 与节流修正**：
   * 新增 `bool HasBusySlots() const`（遍历 3 个 `Slot::busy`，无任何 GL 调用）。
   * 新增 `bool deferFlush = false` 参数：当调用点紧邻 `SwapOutputBuffers()`（如 `PresentRenderImpl`）时传 `true`，**省略 `glFlush()`**，由 `eglSwapBuffers()` 统一批量提交，消除额外内核 DRM `execbuf` ioctl 与 GPU 管线气泡；在独立路径（如 `LinuxRendererGLES` / `DRMPRIMEGLES`）保持 `glFlush()`。
   * **修正 `ShouldThrottle()`**：拆分检查与提交——仅在找到空闲 `Slot` 且 GL 提交成功后才更新 `m_lastSubmittedMs` / `m_lastSubmittedPts`，避免因瞬时槽满白等一个完整周期。
   * 单轨普通路径默认最小间隔：`200 ms`（5 Hz，暂停同帧 `250 ms`）；双轨辅轨间隔由 `CAVTelemetryService::ShouldSampleAuxVideo()` 统一调度（`SubmitRawPlanes` / `auxOnly` 路径不再叠加二级节流）。

### 4.5 `xbmc/utils/avtelemetry/AVTelemetryMath.h` & `.cpp`
1. **`PqToNits()` 查表加速（4096 项静态 float LUT）**：
   * 保留现有解析实现 `PqToNitsExact()` 用于初始化静态表与高精度校验，`PqToNits(float pq)` 内部改为 **4096 项 `static const std::array<float, 4097>` + 线性插值**（16 KB 驻留 L1 Cache，全 `[0, 1]` 相对误差 `< 1e-5`），将 `64×36` 的 13,824 次 `std::pow()` 降为数组查表，CPU Worker 耗时压至 **`< 0.03 ms`**。
2. **统一像素分析内核（严禁复制粘贴统计循环）**：
   * 在 `AVTelemetryMath.cpp` 中提取共享统计累加器（直方图、分位 `lumaList`、暗部 `< 0.5 nit`、高光 `> 1000 nit`、色域分类）：
     * 当 `doviSource.active == true` 时，使用 §3.1 的 5 行公式将 `(c0, c1, c2)` 转为线性 BT.2020 `(rNits, gNits, bNits)`；
     * **黑边处理**：当 `doviSource.active == true` 时**跳过 raw 域 `rowActive()`**；若 `l5Cropped == false`（如流媒体硬黑边但 RPU L5=0），在线性亮度算出后对 `width × height` 的 `luma` 网格执行行/列黑边剔除（阈值 `luma > 0.05f` nit），再做直方图/分位/色域聚合；若 `l5Cropped == true` 则直接聚合全部 `2,304` 点。
     * **【关键！严禁传 `rNits / 10000.0f`】色域分类归一化**：  
       `ClassifyGamutTier()`（`AVTelemetryMath.cpp:236`）使用固定绝对容差 `eps = -0.005f`，因此**必须复用现有最大分量归一化**：
       ```cpp
       if (luma > 0.1f)
       {
         const float norm = 1.0f / std::max({rNits, gNits, bNits, 1e-6f});
         const int tier = ClassifyGamutTier(rNits * norm, gNits * norm, bNits * norm,
                                            VideoPrimariesKind::BT2020);
         ...
       }
       ```
       （若错误传入 `rNits / 10000.0f`，400 nit 以下的 P3/BT.2020 饱和像素会几乎全部被误判为 BT.709！）
3. **修正 `CTelemetryTimeline` 全片统计分母（`AVTelemetryMath.h/.cpp`）**：
   * `RecordVideo(double timeSec, const VideoFrameMetrics& frame)`：
     * 记录 `vAvgSum / vMaxNits / vMinNits / vSamples`；
     * 仅当 `frame.hasPixelStats` 为 `false` 且该桶尚无真实像素 P99 时，才用 `frame.p99Nits` 作为 `vP99MaxNits` 估算兜底；
     * **不再**在此处累加 `vHighlightSum / vDarkSum / vBt709Sum / vP3Sum / vBt2020Sum`（或仅在非双轨单轨调用时同时调用 `RecordVideoDistribution()`）。
   * 新增 `RecordVideoDistribution(double timeSec, const VideoFrameMetrics& frame)`：
     * 累加 `vHighlightSum / vDarkSum / vBt709Sum / vP3Sum / vBt2020Sum`、更新 `vRealP99MaxNits = std::max(vRealP99MaxNits, frame.p99Nits)`、递增 `++b.vDistSamples`（**不递增 `b.vSamples`**）。
   * 更新 `ComputeVideoStats()`：
     * 亮度均值/极值/帧数仍按 `b.vSamples > 0` 与 `observedSec` 汇总；
     * `hiPct / darkPct / bt709 / p3 / bt2020` **单独按 `b.vDistSamples > 0` 的桶用 `1.0 / b.vDistSamples` 求每秒均值，再除以 `distObservedSec`**（保证 `bt709 + p3 + bt2020 == 100%`，零稀释！）；
     * `stats.p99MaxNits` 优先取全片 `max(b.vRealP99MaxNits)`（有任意真实像素样本时绝不被 L0 估算值覆盖）。
4. **`SerializeSnapshotJson()`**：
   * 在 `vf` 中增加 `"hasPix":true/false` 与 `"pixSrc":"..."`（如 `"DV-CCM"`、`"DV-PQ"`、`"YUV"`）。

### 4.6 `xbmc/utils/avtelemetry/AVTelemetryService.h` & `.cpp`
1. **根除冻结残留与 Seek 串帧 Bug**：
   * 删除 `FeedVideoL0()` 中沿用旧 `histogram` / `bt709Pct` / `p3Pct` / `bt2020Pct` 的旧代码。
   * 维护独立辅轨分布快照 `m_auxDist` + `m_auxTimestampMs` 及单调递增原子版本号 `std::atomic<uint64_t> m_videoEpoch{1}`：
     * `OnPlaybackStarted()`、`OnPlaybackStopped()`、`OnSeek()` 均执行 `m_videoEpoch.fetch_add(1)`，清空 `m_auxDist`、`m_auxTimestampMs = 0`、`m_lastRecordedPtsSec = -1.0`、`m_sceneCutPending = false` 以及 `m_videoJobs` 队列；
     * `FeedVideoL0()` 仅当 `m_auxDist.valid && (NowMs() - m_auxTimestampMs < 5000)` 时将 `m_auxDist` 合并进 `m_latestVideoFrame`，超时或 Seek 自动清零。
2. **主轨按 PTS 去重（杜绝 60Hz 刷新/OSD 重绘双计）**：
   * 在 `FeedVideoL0()` 中记录 `m_lastRecordedPtsSec`：当 `ptsSec >= 0.0 && std::fabs(ptsSec - m_lastRecordedPtsSec) < 1e-4` 时，允许更新 `m_latestVideoFrame`，但**不再重复调用 `m_timeline.RecordVideo()`**，保证 23.976fps 片源在 60Hz 显示或 OSD 动画期间 `vm.frames / vm.sec` 仍精确为 `23.98 fps`。
3. **双轨合并逻辑（`VideoWorkerLoop()`）**：
   * 拿到 `FrameJob` 后，先校验 `job.epoch == m_videoEpoch.load(std::memory_order_acquire)`，过期任务直接丢弃。
   * 当 `job.auxOnly == true`（辅轨任务）：
     * 更新 `m_auxDist` 与 `m_auxTimestampMs = NowMs()`，并同步刷新 `m_latestVideoFrame` 的分布字段（`histogram`, `darkPct`, `highlightPct`, `bt709Pct`, `p3Pct`, `bt2020Pct`, `p95Nits`, `p99Nits`, `hasPixelStats = true`, `pixelSource = job.pixelSource`）；
     * **绝不覆盖 `m_latestVideoFrame.{minNits, avgNits, maxNits, source}`**；
     * 在 `m_playing && !m_paused` 时调用 `m_timeline.RecordVideoDistribution(m_timeSec, vf)`（不递增 `vSamples` / `frameCount`）。
   * 当 `job.auxOnly == false`（单轨普通任务）：
     * 完整写入 `m_latestVideoFrame`（`hasPixelStats = true`），并依次调用 `m_timeline.RecordVideo()` 与 `m_timeline.RecordVideoDistribution()`。
4. **精准切镜头与余量自适应调度（防渐变狂刷）**：
   * 在 `ExtractDoviFields()` 中增加读取 `bool sceneRefresh = (col->scene_refresh_flag != 0);`。
   * `FeedVideoDoviL1()` 与 `FeedVideoL0()`（新增可选参数 `bool sceneRefresh = false`）：
     * 当 `sceneRefresh == true`（RPU `scene_refresh_flag` 或 `dvbridge_measured_l1::refresh`）：置位 `m_sceneCutPending = true`（高优先级切镜头，防抖 **`250 ms`**）；
     * 无 `sceneRefresh` 标记时，仅当 `|avgPq - m_lastL1[1]| >= 64 || |maxPq - m_lastL1[2]| >= 128` 才置位 `m_l1JumpPending = true`（宽阈值兜底，防抖 **`500 ms`**），彻底避免慢淡入/摇镜头触发 6.6 Hz 狂刷！
   * 提供 `bool ShouldSampleAuxVideo(double gpuHeadroomMs)`（渲染线程调用，**不依赖 `NeedsVideoL1Sample()`**）：
     * 若 `!IsActive()` 返回 `false`；
     * 若 `gpuHeadroomMs >= 0.0 && gpuHeadroomMs < 2.0` 返回 `false`；
     * 兜底间隔 `intervalMs = (gpuHeadroomMs >= 0.0 && gpuHeadroomMs < 5.0) ? 2500 : 1200`；
     * 计算 `elapsed = NowMs() - m_lastAuxSubmitMs`：
       * 若 `(m_sceneCutPending && elapsed >= 250) || (m_l1JumpPending && elapsed >= 500) || (elapsed >= intervalMs)`，返回 `true`（仅在实际提交成功后消费 `m_sceneCutPending` / `m_l1JumpPending` 并更新 `m_lastAuxSubmitMs = now`）。
5. **新增接口**：
   * `bool HasPendingVideoGL() const { return m_videoGL.HasBusySlots(); }`
   * `bool SubmitVideoDoviSource(unsigned int tex0, unsigned int tex1, const float uvRect[4], bool l5Cropped, const DoviSourceColorParams& cp, double ptsSec, bool deferFlush);`
   * 为 `SubmitVideoGL2D()` / `SubmitVideoGLYUV()` 增加可选参数 `bool auxOnly = false, bool deferFlush = false`（供 LL/Converted DV 与 `RenderPlainMapping` `L0-DTM` 复用）。

### 4.7 `xbmc/windowing/gbm/WinSystemGbmGLESContext.cpp` & `.h`
严格拆分为 **4 个低耦合挂载点**，实现全格式双轨 + 零计时器污染 + 1 帧极速回收：

1. **成员变量（`WinSystemGbmGLESContext.h`）**：
```cpp
struct DVTelemetryPending
{
  bool valid = false;
  bool doviProfile5 = false;
  unsigned int inputTex0 = 0;
  unsigned int inputTex1 = 0;
  dvbridge_gl_layout inputLayout = DVBRIDGE_P010;
  double ptsSec = -1.0;
};
DVTelemetryPending m_dvTelemetryPending{};
```

2. **挂载点 A：`PresentRenderImpl()` 顶部（`m_dvRepeat` 早退第 649 行之前）**：
```cpp
if (auto& telemetry = KODI::UTILS::AVTELEMETRY::CAVTelemetryService::Get();
    telemetry.IsActive() && telemetry.HasPendingVideoGL())
{
  telemetry.CollectVideoGL();
}
```

3. **挂载点 B：`RenderDVBridge()` 内（约 line 9762，严格零 GPU 操作！）**：
```cpp
m_dvTelemetryPending = {};
if (m_dvFrame && m_dvBridge && KODI::UTILS::AVTELEMETRY::CAVTelemetryService::Get().IsActive())
{
  auto& telemetry = KODI::UTILS::AVTELEMETRY::CAVTelemetryService::Get();
  const double ptsSec = layer.pts != DVD_NOPTS_VALUE ? layer.pts / DVD_TIME_BASE : -1.0;
  const auto* doviPtr = metadata.Data();
  telemetry.FeedPictureColorAndHdr(AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                                   false, 10, nullptr, nullptr, doviPtr, metadata.Size(),
                                   "Dolby Vision");

  // Main track (0 GPU, 0 lag): if L0-DV / L0-HDR10+ / L0-Vivid did not already feed this frame,
  // ingest current frame's RPU L1+L5+scene_refresh_flag.
  if (telemetry.NeedsVideoL1Sample())
  {
    if (!telemetry.FeedVideoDoviL1(doviPtr, metadata.Size(), ptsSec, "DV-L1") &&
        m_dvBridge->GetPresentedDetail().valid && m_dvBridge->GetPresentedDetail().l1[0] >= 0)
    {
      const auto& d = m_dvBridge->GetPresentedDetail();
      telemetry.FeedVideoL0(d.l1[0], d.l1[1], d.l1[2], d.l5, ptsSec, "DV-L1");
    }
  }

  // Defer GPU aux pass until after DVGpuTimerMark(false) in PresentRenderImpl() so we never
  // pollute hades.dv.gpu / prepareMs / CDVStepDown / CDVGuiLevel.
  m_dvTelemetryPending.valid = true;
  m_dvTelemetryPending.doviProfile5 = telemetry.IsDoviProfile5(doviPtr, metadata.Size());
  m_dvTelemetryPending.inputTex0 = layer.planes[0].texture;
  m_dvTelemetryPending.inputTex1 = layer.planes[1].texture;
  m_dvTelemetryPending.inputLayout = layer.layout;
  m_dvTelemetryPending.ptsSec = ptsSec;
}
```
*(同时在 `DVMeasuredMetadata` / `DVHdr10PlusMetadata` / `DVHdrVividMetadata` 调用 `FeedVideoL0` 处顺带传入 `l1.refresh` 触发精准切镜头。)*

4. **挂载点 C：`PresentRenderImpl()` 中 `DVGpuTimerMark(false)` 之后、`SwapOutputBuffers()` 之前（约 line 725）**：
```cpp
if (m_dvTelemetryPending.valid && m_dvBridge)
{
  const auto pending = std::exchange(m_dvTelemetryPending, {});
  auto& telemetry = KODI::UTILS::AVTELEMETRY::CAVTelemetryService::Get();
  const double headroomMs = (m_dvLastWindow.valid && m_dvLastWindow.gpuMs >= 0 &&
                             m_dvLastWindow.periodMs > 0)
                                ? (m_dvLastWindow.periodMs - m_dvLastWindow.gpuMs)
                                : -1.0;
  if (telemetry.ShouldSampleAuxVideo(headroomMs))
  {
    dvbridge_telemetry_source src{};
    if (m_dvBridge->GetSourceTelemetryView(src))
    {
      // Tier 1a: Source Transport (P5 / P7 FEL / P8.1, including identity_taken P010)
      const unsigned int tex0 = src.identity_taken ? pending.inputTex0 : src.planes[0];
      const unsigned int tex1 = src.identity_taken ? pending.inputTex1 : src.planes[1];
      if (tex0 && tex1)
      {
        KODI::UTILS::AVTELEMETRY::DoviSourceColorParams cp;
        cp.active = true;
        std::copy_n(src.ycc_forward, 9, cp.yccForward.begin());
        std::copy_n(src.offset, 3, cp.offset.begin());
        std::copy_n(src.lms_forward, 9, cp.lmsForward.begin());
        cp.affine = (src.affine != 0);
        telemetry.SubmitVideoDoviSource(tex0, tex1, src.uv_rect, src.l5_cropped, cp,
                                        pending.ptsSec, /*deferFlush=*/true);
      }
    }
    else if (m_dvBridge->HasWholePQTexture() && (!hadDrawnOver || m_dvBridge->GuiInPlace()))
    {
      // Tier 1b: Converted / Low-Latency whole clean PQ texture (no OSD baked in)
      telemetry.SubmitVideoGL2D(m_dvBridge->GetPQTexture(),
                                KODI::UTILS::AVTELEMETRY::VideoTransferKind::PQ,
                                KODI::UTILS::AVTELEMETRY::VideoPrimariesKind::BT2020,
                                pending.ptsSec, /*flipY=*/true, /*auxOnly=*/true,
                                /*deferFlush=*/true);
    }
    else if (!pending.doviProfile5 && pending.inputTex0 && pending.inputTex1 &&
             (pending.inputLayout == DVBRIDGE_P010 || pending.inputLayout == DVBRIDGE_P012 ||
              pending.inputLayout == DVBRIDGE_P016 || pending.inputLayout == DVBRIDGE_NV12))
    {
      // Tier 1c fallback: Direct Converted/LL or OSD-composited Converted (non-P5 2-plane PQ YUV)
      telemetry.SubmitVideoGLYUV(pending.inputTex0, pending.inputTex1, 0, 2, /*bt2020=*/true,
                                 /*fullRange=*/false, 1.0f,
                                 KODI::UTILS::AVTELEMETRY::VideoTransferKind::PQ,
                                 KODI::UTILS::AVTELEMETRY::VideoPrimariesKind::BT2020,
                                 pending.ptsSec, /*auxOnly=*/true, /*deferFlush=*/true);
    }
  }
}
```
*(注意在 line 702 清零 `m_dvDrawnOver` 之前先保存 `const bool hadDrawnOver = m_dvDrawnOver;`。)*

5. **挂载点 D：`RenderPlainMapping()`（约 line 6660，补齐 HDR10 DTM / HLG 实测双轨）**：
```cpp
auto& telemetry = KODI::UTILS::AVTELEMETRY::CAVTelemetryService::Get();
if (telemetry.IsActive())
{
  const auto xfer = plain.hlg ? KODI::UTILS::AVTELEMETRY::VideoTransferKind::HLG
                              : KODI::UTILS::AVTELEMETRY::VideoTransferKind::PQ;
  const double ptsSec = layer.pts != DVD_NOPTS_VALUE ? layer.pts / DVD_TIME_BASE : -1.0;
  if (!pL1 && telemetry.NeedsVideoL1Sample())
  {
    telemetry.SubmitVideoGLYUV(layer.planes[0].texture, layer.planes[1].texture, 0, 2, true,
                               plain.full_range, 1.0f, xfer,
                               KODI::UTILS::AVTELEMETRY::VideoPrimariesKind::BT2020, ptsSec,
                               /*auxOnly=*/false, /*deferFlush=*/false);
  }
  else if (pL1 && telemetry.ShouldSampleAuxVideo(-1.0))
  {
    telemetry.SubmitVideoGLYUV(layer.planes[0].texture, layer.planes[1].texture, 0, 2, true,
                               plain.full_range, 1.0f, xfer,
                               KODI::UTILS::AVTELEMETRY::VideoPrimariesKind::BT2020, ptsSec,
                               /*auxOnly=*/true, /*deferFlush=*/false);
  }
}
```

### 4.8 `xbmc/utils/avtelemetry/AVTelemetryWebUI.h`
* `vSrcTag` 展示双轨来源：`vf.hasPix && vf.pixSrc` 时显示 `采样源: ${vf.src} + ${vf.pixSrc} (64×36)`（例如 `DV-L1 + DV-CCM (64×36)`、`L0-DTM + YUV (64×36)`），纯元数据时显示 `采样源: ${vf.src} (零GPU)`。
* `vfP95` / `vfP99`：当 `vf.hasPix === true` 时去掉估算波浪号 `~`，显示真实像素分位数。
* 当 `vf.hasPix === false` 时，`vHiDarkText` 显示 `'零GPU元数据模式 · 等待辅轨'`，色域显示 `'--'`。

---

## 5. 单元测试与实机验证清单

### 5.1 主机单元测试（`tools/regress/fork/avtelemetry_test.cpp`）
实施 Agent 必须补充以下 8 项测试并运行 `./tools/regress/fork/run-fork-tests.sh` 全部通过：
1. **Profile 5 非仿射 IPT-PQ-c2 还原测试**：构造已知 BT.2020 线性红/绿/白基准色，反向编码为 Profile 5 空间，输入 `AnalyzeDoviSourceThumbnail(affine = false)`，断言还原后的 `avgNits` / `maxNits` 与 `ClassifyGamutTier`（纯绿 -> BT.2020，中性白 -> BT.709）误差 `< 1%`。
2. **Profile 7/8 仿射 YCbCr 还原测试**：输入 BT.2020 Limited PQ 100 nit / 1000 nit，断言 `AnalyzeDoviSourceThumbnail(affine = true)` 精度误差 `< 1%`。
3. **`ClassifyGamutTier` 低亮度归一化防回归测试**：输入 10 nit 与 100 nit 的纯 DCI-P3 与纯 BT.2020 线性像素，断言 `AnalyzeDoviSourceThumbnail` 分类结果分别为 100% P3 与 100% BT.2020（绝不会因未按 max 分量归一化而误判为 BT.709）。
4. **`PqToNits` LUT 精度测试**：遍历 `[0.0, 1.0]` 密集采样点与 0..4095 全部 12-bit 码值，断言 LUT 与解析 ST 2084 公式相对误差 `< 0.01%`。
5. **双轨防双计 + 独立 `vDistSamples` 分母测试**：连续 3 秒内每秒喂入 24 帧主轨 `RecordVideo`（其中仅第 0、2 秒各有 1 次 `RecordVideoDistribution` 辅轨更新，且第 1 秒包含重复 PTS 帧），断言 `vm.frameCount` 严格等于唯一帧数、全片 `vm.bt709 + vm.p3 + vm.bt2020 == 100.0 ± 0.1%`，且 `vm.p99Max` 取真实像素值而非 L0 88% 估算值。
6. **L5=0 硬黑边剔除 & `o.a = -1.0` 防爆表测试**：构造上下各 12.5% 黑边的 `64×36` raw YCC 帧（`l5Cropped = false`，`o.a = -1.0`），断言黑边行被线性亮度检测剔除且 `maxNits` 不出现 10000 nit 爆表。
7. **超时过期防冻结测试**：超过 5s 无辅轨更新后，切回 `DV-L1` 时 `vf.hasPixelStats == false` 且 `vf.histogram` 归零。
8. **Seek `epoch` 串帧丢弃测试**：提交旧 `epoch` 的 `FrameJob`，调用 `OnSeek()` 后让旧任务完成，断言该任务被丢弃、不污染新画面统计。

### 5.2 补丁与编译校验
1. 将改动重新生成至 `projects/Generic/patches/kodi/x86-fork/kodi-0850-avtelemetry-realtime-web-console.patch`，验证 `patch -p1 --dry-run --fuzz=0` 对所有文件 0 冲突。
2. 仅在用户明确授权编译后，执行 `PROJECT=Generic ARCH=x86_64 ./scripts/build_mt kodi && PROJECT=Generic ARCH=x86_64 ./scripts/image release` 打包并升级测试机。

### 5.3 测试机实机验收标准（`192.168.50.9` N100）
1. **DV Profile 7 FEL（《变形金刚3》/《海洋奇缘2》）**：
   * 播放第 1 秒起即出现实时跳动的 32 桶直方图与非零 `BT.709 / DCI-P3 / BT.2020` 色域占比；
   * 切镜头时直方图/色域在 **1~2 帧内（< 100ms）** 即时刷新，慢淡入/摇镜头时不出现高频狂刷；
   * `vm.frames / vm.sec ≈ 23.98 fps`（零双计），且全片 `vm.bt709 + vm.p3 + vm.bt2020 ≈ 100%`；
   * `kodi-diag eval le 20` 必须 **`PASS`**（`24.0 fps`，0 丢帧，0 underflow，0 错误日志），且 `hades.dv.gpu` 相对关闭网页无任何统计漂移（因完全在 `DVGpuTimerMark(false)` 之后提交）。
2. **DV Profile 5（流媒体单层 IPTPQc2 片源）**：
   * 实时显示正确的亮度直方图（与 RPU `L1` 量级一致，不会全黑或过曝）和合理的 `BT.709 / P3 / BT.2020` 色域占比。
3. **HDR10 DTM / HDR Vivid / Low-Latency DV + OSD**：
   * 全部可见实时直方图与色域占比（不再因 `L0-*` 或 `GuiInPlace()` 变成空白）；Seek 后瞬时清零刷新，无旧帧残留。
4. **关闭网页零开销校验**：
   * 关闭全部浏览器标签页后，`kodi.log` 打印 `AVTelemetry: all Web clients disconnected, idle zero-cost mode active`，GPU/音频/系统采样全部停机且后台线程 0 定时唤醒。
