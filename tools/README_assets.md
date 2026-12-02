# 外部素材：打包、上传与拉取

## 状态：已上传并验证（2026-12-03）✅

素材包已发布到 GitHub Release，并完成端到端验证。**新环境直接跑第 3 节的拉取命令即可，无需再次下载验证。**

| 项目 | 值 |
|---|---|
| Release | `assets-20261202`（仓库 `Mamekokwai/260604-Embed_EyeCare_ESP32S3_Eye_protection_instrument`） |
| 直链 | `https://github.com/Mamekokwai/260604-Embed_EyeCare_ESP32S3_Eye_protection_instrument/releases/download/assets-20261202/eyecare_assets_20261202.zip` |
| 压缩包 | 109 MB / 104 个文件 / ZIP 存储模式（未二次压缩） |
| SHA256 | `066d41b84839e564af8bfec77c69e149fd5d3300db06af6ecad4370bf2efe8c0` |
| 验证记录 | 本地下载包 SHA256 匹配 → 解压 104 项 → `fetch_assets.py --verify-only` 全部通过（104/104） |

配置已写入 `tools/assets.config.json`，`python tools/fetch_assets.py` 开箱即用。

> 注：若所在网络访问 GitHub Release 慢或不稳，配置好代理后运行即可；脚本默认优先直连，失败会回退到环境变量代理。

---

## 1. 素材内容

整理在父目录：

```
E:\Works\2026\0604-Embed_EyeCare_ESP32S3_320x320\Software\external_assets\
├── bundle\                      ← 已上传的内容（约 109 MB，104 个文件）
│   ├── Public\SD_Source\        ← 视频、音频、字体、图片
│   ├── Public\UI\               ← UI 设计源文件与导出图
│   └── main\                    ← Sequence_3s.avi、testimage_0.rgb565
└── optional\                    ← 可选参考，未上传
    ├── sample\                  ← 参考项目（113 MB）
    └── info_HTML\               ← 网页资料（2.3 MB）
```

压缩包内路径保持为仓库相对路径，未套 `bundle/` 外层：

```
Public/SD_Source/...
Public/UI/...
main/Sequence_3s.avi
main/testimage_0.rgb565
```

## 2. 重新打包（仅素材变更时需要）

在 `external_assets\bundle` 目录执行：

```bash
# zip（视频本身已压缩，用 -0 存储模式更快）
zip -0 -r ../eyecare_assets_20261202.zip Public main

# 计算压缩包 SHA256
sha256sum ../eyecare_assets_20261202.zip
```

上传新 Release 后，把新链接与 SHA256 写进 `tools/assets.config.json`，并重新生成第 4 节的清单。

## 3. 拉取与校验

在仓库根目录：

```bash
# 下载 + 校验压缩包 + 校验每个文件 + 安装到对应路径
python tools/fetch_assets.py

# 只校验本地文件（不下载）
python tools/fetch_assets.py --verify-only

# 临时用别的链接
python tools/fetch_assets.py --url "https://..." --sha256 "..." --force
```

脚本行为：
1. 下载压缩包并校验整体 SHA256（防止下载损坏或被替换）。
2. 解压后按 `tools/assets.sha256` 逐文件校验（104 项）。
3. 全部通过后才复制到 `Public/SD_Source/`、`Public/UI/`、`main/`。
4. 复制完成后再校验一次，确保落盘无损。
5. 任一步失败即退出，不会留下半成品。

## 4. 清单维护

`tools/assets.sha256` 由 `external_assets/bundle` 生成。素材变更后重新生成：

```bash
python -c "import hashlib,pathlib,sys; b=pathlib.Path(sys.argv[1]); print('\n'.join(f'{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(b).as_posix()}' for p in sorted(b.rglob('*')) if p.is_file()))" external_assets/bundle > tools/assets.sha256
```

## 5. 注意

- 这些素材已不在 git 历史中；新克隆的仓库必须跑一次拉取脚本才能构建完整 SD 卡内容。
- `main/canon.pcm` 仍保留在仓库里，因为 `main/CMakeLists.txt` 的 `EMBED_FILES` 直接引用它，体积仅 640 KB。
- `tools/gbk16_font.bin` 可用 `tools/generate_gbk16_font.ps1` 重新生成，不再入库。
- 本机代理 `127.0.0.1:54520`（会话注入，端口会变）与 Clash 混合端口 `7897` 均可用；脚本默认直连优先、失败回退环境代理。
