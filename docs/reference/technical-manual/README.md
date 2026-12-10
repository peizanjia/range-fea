# Range FEA 技术使用手册

本目录维护单册 PDF 的源文件。正文按工作区、模型、网格、物理设置、分析、作业、结果、智能体和压电控制编排。目录、插图清单和表格清单从正文生成。

## 编译

需要 XeLaTeX、latexmk、CTeX、TeX Gyre Termes、Termes Math、Heros、DejaVu Sans Mono，以及 Noto Serif CJK SC、Noto Sans CJK SC 和 Noto Sans Mono CJK SC。从本目录执行以下命令，编译输出保存在仓库的 `build/` 内。

```bash
repo_dir=$(git rev-parse --show-toplevel)
manual_build="$repo_dir/build/technical-manual"
mkdir -p "$manual_build"/{tmp,texvar,texconfig,cache}
env TMPDIR="$manual_build/tmp" XDG_CACHE_HOME="$manual_build/cache" \
    TEXMFVAR="$manual_build/texvar" TEXMFCONFIG="$manual_build/texconfig" \
    latexmk -norc -xelatex -interaction=nonstopmode -halt-on-error \
    -outdir="$manual_build" manual.tex
```

## 图源

静力、局部自适应、智能体修复、压电比较和天线试验采用[课程实跑原图](../../rounds/2026-12-10-user-manual/figures)。草图与二维剖分使用[框架建模实拍](../../rounds/2026-12-08-coursework-interface/beamer/figures)。本目录的 `figures/` 保存版面用的实际截图裁剪。

| 文件 | 截图来源和范围 |
|---|---|
| `cover-frame`、`support-scope`、`line-load` | 从课程无孔框架 F08、F04、F05 裁剪，分别保留结果外形、约束范围和线组载荷。 |
| `task-flow`、`matrix-solver`、`preflight-dialog` | Range FEA 1.3.0 的无孔框架静力副本，核对任务树、迭代设置及预检。 |
| `static-animation`、`report-settings`、`recovery-entry` | 同一桌面运行会话。静力作业 2026121020580001 成功，实际生成 PDF 和 Markdown 分析报告。恢复图用于定位控件。 |
| `modal-settings`、`modal-shape` | 无孔框架独立模态副本。原生作业 2026121022430001 成功，保存四阶结果，第一阶显示约 10.0426 Hz。 |
| `cantilever-template` | 空白文档选中 `cantileverBeam`，截取模板和器件设置。 |
| `piezo-run-preview`、`piezo-accepted` | 从课程原图 P02-run、P04 裁剪，保留提交前检查和接受记录的读取界面。 |
| `tetra-setup` | 课程版本的闭合梁表面体网格演示，截取四面体网格设置对话框。 |

界面补拍使用 Linux Qt xcb 和软件 OpenGL，原图、静力及模态作业记录在本机的 `artifacts/user-manual-20261210/technical-handbook/`。手册范围、版式参考与相关课程附件见[本轮入口](../../rounds/2026-12-10-user-manual/README.md)。
