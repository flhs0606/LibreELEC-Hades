# Agent 上游同步与 Fork 架构指南（Upstream Sync Runbook）

> **定位**：面向 AI Agent 的可执行作业手册。当上游 `upstream/main`（`https://github.com/hadesdevls/LibreELEC-Hades.git`）发布新版本或大型重构时，严格按照本文档执行审计、迁移、补丁收敛与验证。
> **前提**：先遵守根目录 [AGENTS.md](../AGENTS.md) 与 [STANDARDS.md](../STANDARDS.md) 的全部红线。

---

## 一、核心红线（Hard Guardrails）

1. **禁止 `git merge upstream/main`**：本仓 `main` 始终保持为挂在 `upstream/main` 之上的**线性提交栈**。大版本同步一律采用「备份旧分支 → 基于新 `upstream/main` 重建同步分支 → 分层迁移」的方式。
2. **禁止推送与外部交互**：严禁 `git push`（尤其是 `--force`），严禁创建/评论 GitHub Issue 或 PR。一切工作保持本地。
3. **禁止整目录删 `build.*`、禁止擅自跑全量镜像构建**：只用 `./scripts/clean <pkg>` 和 `./scripts/build_mt <pkg>` 单包验证；除非用户明确要求，禁止执行 `make` / `make image` / `./scripts/image`。
4. **先审计、获确认、再动代码（Gate 门禁）**：完成 Phase 1 的差异分析与功能处置表后，**必须暂停并向用户确认取舍**（尤其是上游已覆盖功能的退役决策），再开始修改代码或切分支。
5. **`build.*/build/` 仅作临时工作区**：任何源码修改都必须导出为仓库内的 `.patch` 文件，并通过 `./scripts/clean <pkg> && ./scripts/unpack <pkg>` 验证干净应用（0 reject、尽量 0 fuzzy）。

---

## 二、降低同步成本的长期架构约定

无论日常开发还是大版本同步，都必须维持以下 5 项结构纪律：

### 2.1 补丁命名空间完全隔离（永不与上游撞号）
依据 [scripts/unpack](../scripts/unpack) 的补丁加载顺序：
1. `packages/<pkg>/patches/*.patch`
2. `projects/Generic/patches/<pkg>/*.patch`
3. `projects/Generic/patches/<pkg>/<PATCH_ARCH>/*.patch`（`x86_64` 为 `x86`）
4. `projects/Generic/patches/<pkg>/<PKG_PATCH_DIRS>/*.patch`

本仓补丁必须按以下规则隔离：
- **Kodi**：统一存放于独立目录 **`projects/Generic/patches/kodi/x86-fork/`**，并在 [packages/mediacenter/kodi/package.mk](../packages/mediacenter/kodi/package.mk) 的 `PKG_PATCH_DIRS` 末尾仅追加 `x86-fork`（例如 `PKG_PATCH_DIRS+=" x86-2 x86-3 x86-4 x86-5 x86-6 x86-fork"`）。**禁止**把本仓补丁混入上游的 `x86` / `x86-2` / `x86-3` 等目录。
- **上游补丁位于 `packages/` 下的包**（如 `LibreELEC-settings`、`libplacebo`）：本仓补丁放到 **`projects/Generic/patches/<pkg>/`**，无需修改其 `package.mk` 即可自动排在上游所有补丁之后。
- **上游补丁已位于 `projects/Generic/patches/<pkg>/` 下的包**（如 `ffmpeg`）：本仓补丁放到 **`projects/Generic/patches/<pkg>/x86/`**（或以 `z-fork-NN-*.patch` 命名），确保按字典序/目录序严格排在上游 `*-99xx` 之后。

### 2.2 单功能单补丁（One Feature = One Patch）
- **禁止对本仓已有补丁追加 `fix-*` 增量补丁**。修复自有功能缺陷或适配上游时，直接更新对应功能补丁本身并重新导出。
- `projects/Generic/patches/kodi/x86-fork/` 采用固定功能号段，保持补丁总数精简（建议 10 个以内）：

| 号段 | 职责 | 说明 |
| :--- | :--- | :--- |
| `0100` | PGS 中文 OCR | 独立文件为主（`PGS*.cpp` / `FindONNXRuntime.cmake`） |
| `0200` | HDR Vivid → DV 8.1 | 含 demuxer / GPU L1 测量 / Ch9-10 shader 映射（合为单补丁） |
| `0300` | Projector DTM | 含质量预设、fast mode、step-down 级别（合为单补丁） |
| `0400` / `0410` | VideoRenderers 与字幕优化 | GUI 折叠合成、RGB16 转换、L5 边缘保护与动态字幕偏移（`0400`）；4K50/60 色度缩放快速降级（`0410`） |
| `0500` | VAAPI 复用与 BD 双层配对 | 硬件解码与 m2ts 双层识别 |
| `0600` | AVS2 / AVS3 支持 | 多线程软解、TS probe、扩展名 |
| `0650` | DTS:X / DTS-HD MA 重编码与 Audio Vivid 桥接 | 客户端协议、`CAEEncoderDTSX`、`AEDTSXTranscodePolicy`（从插件 `resources/settings.xml` 读取 6 个开关；单补丁 `kodi-0650-audioengine-dtsx-av3a-bridge.patch`） |
| `0700` | UI 与杂项修复 | CJK 换行、FileItem 封面/非光盘镜像等小补丁 |
| `0800` / `0810` | 文件系统与网络流优化 | 单连接重定向与 host 持久化（`0800`）、`.strm` 碟片镜像秒开与 UDF 缓存（`0810`） |
| `0900` | 简体中文翻译（`zh_CN`） | 永远排在最后，独立生成与刷新 |

### 2.3 低耦合原则（避免侵入上游热点）
- **新逻辑独立成文件**：新增模块写进新 `.c/.cpp/.h`，在上游已有文件（如 `VideoPlayer.cpp`、`WinSystemGbmGLESContext.cpp`、`dvbridge_render.c`）中只保留最小 hook 调用。
- **不重排上游 `settings.xml` 布局**：禁止调整上游已有分组顺序或结构。本仓设置仅做**末尾追加**（融入上游对应分类或放入独立 `<group>`），并同步检查上游的 Reset 列表（如 `xbmc/settings/DisplaySettings.cpp`）。
- **回归测试独立目录**：本仓新增的单元测试与 mutant 脚本统一放在 **`tools/regress/fork/`**，尽量不往上游 `tools/regress/kodi-host/run-kodi-host.sh`、`mutants.py` 等大脚本中间插入代码。
- **字符串 ID 高号段隔离**：
  - 核心字符串使用 `#70000+`，Estuary 皮肤使用 `#75000+`。
  - 插件私有字符串使用插件自身 `resources/language/resource.language.*/strings.po` 的 `#32000+` 号段，不占用核心/皮肤号段。
  - 英文词条仅追加到对应 `.po` 文件末尾；中文翻译集中维护在 `system/language-overrides/resource.language.zh_cn.po` 与 Estuary `zh_cn/strings.po`。

### 2.4 线性提交 5 层结构
`main` 在 `upstream/main` 之上按以下 5 层顺序组织 commit，确保前 3 层在下次同步时几乎零冲突通过：
1. **底座层**：`distributions/LibreELEC/options`（`CUSTOM_VERSION`）、`packages/lang/openjdk/package.mk`（若仍需宿主机 JDK 覆写）、`AGENTS.md` / `docs/agent-upstream-sync.md`
2. **纯新增包层**：`onnxruntime`、`pgs-ocr-model`、`davs2`、`uavs3d` 等完全独立的新包
3. **非 Kodi 定制层**：`linux.x86_64.conf`、`busybox`/`LibreELEC-settings`、`libplacebo`、`ffmpeg`
4. **Kodi 功能层**：`packages/mediacenter/kodi/package.mk` + `projects/Generic/patches/kodi/x86-fork/` + `tools/regress/fork/`
5. **本地化层**：简体中文翻译（始终位于最顶层）

---

## 三、标准同步 SOP（Phase 0 ~ Phase 6）

### Phase 0：检查现场与备份
1. 确认工作区干净（`git status -sb`）。若有未提交改动，先请用户决定提交到 `main` 还是暂存到独立分支。
2. 拉取上游并定位旧基线与新目标：
   ```bash
   git fetch upstream
   OLD_BASE=$(git merge-base HEAD upstream/main)
   NEW_BASE=$(git rev-parse upstream/main)
   git log --oneline --decorate "${OLD_BASE}..${NEW_BASE}" | head -n 40
   ```
3. 打不可变备份分支（假设目标版本为 `vX.Y.Z`）：
   ```bash
   git branch "backup/pre-rebase-vX.Y.Z" main
   ```

### Phase 1：只读审计与“瘦身评估”（Gate 门禁）
在不修改工作区的前提下，执行以下 5 项探测并整理报告：

1. **阅读上游 Release Commit 说明**：重点提取底座变化（Linux、GCC、LLVM、Kodi commit、FFmpeg、libplacebo、OpenJDK/BD-J 机制）及 Kodi 补丁目录变化。
   ```bash
   git log --format="=== %H %d ===%n%s%n%b" --grep="^Hades " "${OLD_BASE}..${NEW_BASE}"
   ```
2. **文件级直接冲突清单**：
   ```bash
   comm -12 \
     <(git diff --name-only "${OLD_BASE}..HEAD" | sort) \
     <(git diff --name-only "${OLD_BASE}..${NEW_BASE}" | sort)
   ```
3. **补丁目录与编号检查**：检查上游 `packages/mediacenter/kodi/package.mk` 的 `PKG_PATCH_DIRS` 列表，以及 `ffmpeg`、`LibreELEC-settings`、`libplacebo` 是否出现新目录或新编号。
4. **字符串 ID 上限扫描**：确认上游新增的 `msgctxt "#..."` 最大值是否逼近或侵入 `#70000+`（core）和 `#75000+`（Estuary）。
   ```bash
   python3 - << 'EOF'
   import subprocess, re
   old = subprocess.check_output(['git', 'merge-base', 'HEAD', 'upstream/main'], text=True).strip()
   diff = subprocess.check_output(['git', 'diff', f'{old}..upstream/main', '--', 'projects/Generic/patches/kodi/'], text=True, errors='ignore')
   ids = sorted({int(m.group(1)) for line in diff.splitlines() if line.startswith('+') for m in re.finditer(r'msgctxt "#(\d+)"', line) if int(m.group(1)) >= 50000})
   estuary = [i for i in ids if 50000 <= i < 58000]
   core = [i for i in ids if i >= 58000]
   print("Upstream max Estuary ID:", estuary[-5:] if estuary else None)
   print("Upstream max Core ID:", core[-5:] if core else None)
   EOF
   ```
5. **功能瘦身审计**：逐项比对本仓功能与上游新特性，将每项归类为：
   - **直接保留**：无语义重叠，直接迁移；
   - **合并/适配**：需适配上游新结构（如设置分类重构、渲染目标变更）；
   - **建议退役**：上游已原生根治或实现同类能力（例如宿主机 JDK 依赖已移除、设置分组已被上游官方重构）。

> **Gate 门禁**：向用户呈现上述审计结论与功能处置表，**等待用户确认后再进入 Phase 2**。

---

### Phase 2：搭建新基线并迁移第 1~3 层（非 Kodi）
1. 基于 `upstream/main` 新建同步分支：
   ```bash
   git checkout -b "sync/vX.Y.Z" upstream/main
   ```
2. 按「底座层 → 纯新增包层 → 非 Kodi 定制层」顺序迁移 commit：
   - `distributions/LibreELEC/options`：保留上游新的 `BUILDER_VERSION`，仅更新 `CUSTOM_VERSION="${CUSTOM_VERSION:-Hades-FvX.Y.Z}"`。
   - 优先淘汰上游已根治的旧 workaround（不要机械搬运）。
   - 若上游升级了 `libplacebo` / `ffmpeg` / `LibreELEC-settings` / `busybox`，立即通过 `unpack` 验证本仓对应补丁是否干净应用，必要时在解包树中刷新。
3. **单包编译与元数据检查**（尤其是上游升级了 GCC / glibc / LLVM 时）：
   ```bash
   ./tools/pkgcheck onnxruntime pgs-ocr-model davs2 uavs3d
   PROJECT=Generic ARCH=x86_64 ./scripts/build_mt onnxruntime
   PROJECT=Generic ARCH=x86_64 ./scripts/build_mt libplacebo
   PROJECT=Generic ARCH=x86_64 ./scripts/build_mt ffmpeg
   PROJECT=Generic ARCH=x86_64 ./scripts/build_mt LibreELEC-settings
   ```
   - 构建失败时，先读 `${BUILD}/.threads/logs/<pkg>.log` 定位根因，不要串行盲跑。

---

### Phase 3：用 Git 3-Way Merge 移植 Kodi 补丁（严禁裸解 `.rej`）
核心思路：把两代「纯净上游解包源码树（已打完上游全部 `x86`+`x86-2`+`x86-3`... 补丁，不含本仓补丁）」构造成同一临时 Git 仓库里的两个基线提交，再用 `git rebase --onto` 让 Git 自动完成三路合并与行号漂移吸收。

操作目录建议放在 `/tmp/kodi-sync-vX.Y.Z`（不污染工作树，完成后删除）：

1. **获取旧基线纯净源码树 (`base-old`)**：
   - 确保主仓库工作区干净后，切到 `${OLD_BASE}`（不含本仓 Kodi 补丁）执行 `PROJECT=Generic ARCH=x86_64 ./scripts/clean kodi && PROJECT=Generic ARCH=x86_64 ./scripts/unpack kodi`。
   - 将解包目录复制到 `/tmp/kodi-sync-vX.Y.Z`（排除 `.git`），初始化 git 并提交为 `base-old`：
     ```bash
     rm -rf /tmp/kodi-sync-vX.Y.Z && mkdir -p /tmp/kodi-sync-vX.Y.Z
     rsync -a --exclude=.git <KODI_OLD_UNPACK_DIR>/ /tmp/kodi-sync-vX.Y.Z/
     cd /tmp/kodi-sync-vX.Y.Z
     git init -b base-old
     git add -A && git commit -q -m "base: upstream old"
     ```
2. **在 `base-old` 上重建本仓“单功能单补丁”栈 (`fork-old`)**：
   - `git checkout -b fork-old base-old`
   - 依次应用旧分支上需要保留的本仓 Kodi 补丁（跳过已决定退役的补丁和最后的 `zh_CN` 翻译补丁），**按 2.2 节的号段合并同功能补丁**，每个功能一个干净 commit（例如 `0100`~`0700`）。
3. **获取新基线纯净源码树 (`base-new`)**：
   - 回到主仓库的 `sync/vX.Y.Z` 分支（此时 `kodi/package.mk` 尚未启用 `x86-fork`），执行：
     ```bash
     PROJECT=Generic ARCH=x86_64 ./scripts/clean kodi
     PROJECT=Generic ARCH=x86_64 ./scripts/unpack kodi
     ```
   - 在 `/tmp/kodi-sync-vX.Y.Z` 从 `base-old` 切出 `base-new` 分支，清空 tracked 文件后用新解包目录 `build.*/build/kodi-<new_ver>/` 完整替换并提交为 `base-new`（其父提交为 `base-old`）：
     ```bash
     cd /tmp/kodi-sync-vX.Y.Z
     git checkout -b base-new base-old
     git rm -rfq .
     rsync -a --exclude=.git <KODI_NEW_UNPACK_DIR>/ .
     git add -A && git commit -q -m "base: upstream vX.Y.Z"
     ```
4. **执行三路 Rebase 并逐功能解决冲突**：
   ```bash
   git checkout fork-old
   git rebase --onto base-new base-old
   ```
   - 解决冲突时逐一核对上游意图（尤其是 `settings.xml` 分类、`WinSystemGbmGLESContext.cpp`、`DVBridgeGLES.cpp`、`dvbridge_render.c`、`OverlayRenderer.cpp`），避免覆盖上游修复。
5. **导出干净补丁并回填到 `x86-fork/`**：
   ```bash
   rm -rf /tmp/kodi-sync-out <REPO>/projects/Generic/patches/kodi/x86-fork
   mkdir -p <REPO>/projects/Generic/patches/kodi/x86-fork
   git format-patch --no-numbered --no-signature base-new..HEAD -o /tmp/kodi-sync-out
   ```
   按 2.2 节的固定编号（`kodi-0100-*.patch`、`kodi-0200-*.patch`...）移入 `projects/Generic/patches/kodi/x86-fork/`。
6. **接入 `kodi/package.mk` 并验证干净解包**：
   - 在 [packages/mediacenter/kodi/package.mk](../packages/mediacenter/kodi/package.mk) 中合入 `onnxruntime pgs-ocr-model`、`-DENABLE_ONNXRUNTIME=ON` 与 `PKG_PATCH_DIRS+=" ... x86-fork"`。
   - 运行干净解包检查：
     ```bash
     PROJECT=Generic ARCH=x86_64 ./scripts/clean kodi
     PROJECT=Generic ARCH=x86_64 ./scripts/unpack kodi
     ```
     必须确认所有 `x86-fork/` 补丁无 reject、无意外 fuzzy 偏移。

---

### Phase 4：Kodi 编译与回归验证
1. 单包编译 Kodi：
   ```bash
   PROJECT=Generic ARCH=x86_64 ./scripts/build_mt kodi
   ```
2. 迁移并运行回归测试：
   - 将本仓自有测试整理到 `tools/regress/fork/`，避免侵入上游 `tools/regress/` 脚本；
   - 运行本仓与上游受影响模块的 host/dvbridge 回归测试（含 mutant 测试，确认断言未失效）。

---

### Phase 5：简体中文翻译收尾（`0900-zh-cn-l10n.patch`）
1. 在已完成 `unpack kodi` 的源码树中，提取上游新版本在 `addons/resource.language.en_gb/resources/strings.po` 与 `addons/skin.estuary/language/resource.language.en_gb/strings.po` 中新增的 `#50000+` 英文词条，与本仓 `zh_CN` 文件比对，补齐缺失翻译与本仓 `#70000+` / `#75000+` 词条。
2. 遵循 Kodi `CPODocument` 要求：每条 `msgctxt/msgid/msgstr` 之间保留空行，清除 NBSP（`\u00a0`）字符，检查无重复 `msgctxt`。
3. 导出为 `projects/Generic/patches/kodi/x86-fork/kodi-0900-language-zh-cn-translations.patch`，重新执行 `clean kodi && unpack kodi && build_mt kodi` 验证。

---

### Phase 6：文档同步、自检与交接
1. 更新 [AGENTS.md](../AGENTS.md)：
   - 若上游新增了补丁目录，刷新「Hades (this fork)」中的补丁目录链说明；
   - 若上游占用逼近 `#70000` / `#75000`，更新安全起始号段说明。
2. 清理 `/tmp/kodi-sync-*` 临时目录，检查 `git status` 与 `git log --oneline upstream/main..HEAD`：
   - 确认符合 5 层线性提交结构，无 AI 残留或临时文件；
   - 确认所有修改过的包通过 `./tools/pkgcheck <pkg>`。
3. **汇报并等待确认**：向用户简明列出：
   - 同步目标版本与上游底座变动；
   - 每个自有功能的迁移/合并/退役结论；
   - 编译与回归测试结果；
   - 待用户确认后，再将本地 `main` 指向 `sync/vX.Y.Z`（不执行 `git push`）。

---

## 四、高频踩坑自查表

- **GCC 大版本升级**（如 GCC 15 → 16）：优先测试 `onnxruntime`、`davs2`、`uavs3d`，常见报错为缺失 `<cstdint>`/`<algorithm>` 或新增 `-Werror` 警告。
- **Kodi `settings.xml` 分类调整**：上游可能迁移设置所属 `<category>`，切勿盲目按旧行号打补丁；同步核对 `DisplaySettings.cpp` 的 Reset 清单与 `SettingConditions.cpp` 的可见性条件。
- **上游 `libplacebo` 升级**：自定义 `pl_shader_color_map_ex` 等优化补丁（如跳过冗余 IPT round-trip）需确认上游是否已合并同类优化或改动了内部变量名。
- **OpenJDK / BD-J**：优先检查上游是否已改变宿主 JDK 依赖（例如改用内置 `buildjdk`），及时删除多余的本地覆写。
- **`.po` 格式问题**：缺少词条间空行会导致 `CPODocument` 静默丢弃后续翻译；提交前用脚本做一遍 `msgctxt` 唯一性与空行校验。
