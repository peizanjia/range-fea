# Range FEA 使用手册设计

2026-12-10。调研 Abaqus/CAE、Ansys Mechanical、COMSOL Multiphysics 和 SOLIDWORKS Simulation 的厂商文档。产品盘点以 `codex/coursework-gui` 的源码基线 `1d2c769` 及该提交记录的子模块为准。手册面向第一次做有限元分析的学生，也供已有模型、需要诊断或复算的用户查阅。正文用中文，菜单和控件沿用界面上的英文。

[使用手册初稿与功能索引](../../reference/USER_GUIDE.md) · [配图与录制清单](SCREENSHOTS.md)

[功能型使用手册的调研与写作样页](FUNCTION_HELP_DESIGN.md)对照三家厂商的文档集、具体参数页和操作页，给出主手册目录、原理与例子的写法及一页“局部自适应加密”示例。课程提交版承担算例教程的角色。

[以 Ansys Mechanical 为参照的单册技术手册目录](TECHNICAL_MANUAL_OUTLINE.md)细化为九章和三个附录，列出 Ansys 全部章级主题的取舍、Range 二级目录、实拍复用和补图位置，并给出载荷设置的排版样页。完整原目录可在 [Ansys 2026 R1](https://ansyshelp.ansys.com/public/Views/Secured/corp/v261/en/wb_sim/ds_Home.html) 展开查看。

本机交付目录为 `artifacts/user-manual-20261210/technical-manual-design/`。其中 PDF 含 42 个二级主题和两页实拍样稿。HTML 和 CSV 按原编号保留 1,216 项导航记录，并给出 217 个二级条目的中文主题。细目沿用所属章或节的编排建议，判断层级在表中注明。

## 技术使用手册

[单册技术使用手册](../../reference/technical-manual/)按上述九章、42 个二级主题及三个附录展开。封面、目录、插图清单和表格清单采用独立页，页码和链接由正文生成。本机交付为 `artifacts/user-manual-20261210/delivery/Range-FEA-技术使用手册.pdf`。为说明作业配置与结果判读，另用无孔框架副本完成一次静力报告导出和四阶模态求解，保留真实设置和振型画面。装置说明新增了空白文档内的压电悬臂模板实拍。

## 课程提交附件

12 月 11 日修订的[工程算例指南](../../reference/technical-manual/case-guide.tex)沿用功能手册的 A4 版式。前四例依次讲解从空白建立无孔框架、欠约束框架、双孔框架与压电悬臂，直到各自的求解、结果判读和导出。第五例用随附天线模型和控制工程完成振动计算与在线观测。本机交付目录为 `artifacts/user-manual-20261210/delivery/`，包含 `Range-FEA-工程算例指南.pdf` 和 `Range-FEA-工程算例复现资料.zip`。

无孔和双孔框架由空模型经原生草图服务重建，使用实际求解器核对位移与整体平衡。故障试验在新建无孔模型复现 CG 失败和恢复支承后的成功结果，两次批准的截图取自另做的 51 节点双孔框架试验。悬臂的四梁单元模板与起算时间在空白文档中核对。从空模型按三配方生成输入后，本轮核对前 1000 个接受步的末端位移及驱动电压，与原生完整运行的数据逐点一致。验收记录位于 `artifacts/user-manual-20261210/case-guide-20261211/`。

[12 月 10 日图文稿](COURSE_ATTACHMENT.md)保留了初版课程附件的动作与数值证据。

本轮截图在 Range FEA 1.3.0 的 Linux 课程构建中采集，使用独立的 Qt xcb 会话和软件 OpenGL。主程序 SHA-256 为 `051f11b0dec2b3f67c4df31b949d4a6fb22a2e1265bcf5e534f5ad25a0e3ac4b`，原生求解器为 `cd9ae99d7790a2e0afd3b9fb1516b9cacd4b3137f5f122b2cf4f1d6794bb2855`。以下目录位于本机仓内 `artifacts/user-manual-20261210/`。

| 实跑 | 核验记录 | 对照 |
|---|---|---|
| 无孔框架 | `baseline/verification.json`、同一目录下的原生作业和 `force-balance.json` | 作业 2026121011190001 成功，竖向反力 1203 N，校核来自结果回读 |
| 智能体修复 | `repair/verification.json` 记录冻结输入、独立作业及结果摘要 | 联机 DeepSeek，失败作业 2026121011200001、修复后成功作业 2026121011230001。修改和复算分别批准 |
| 智能体平面支架 | `planar-agent/` 保存两次实际作业及截图 | 初始作业 2026121011280001，细化作业 2026121011310001。90→218 个 TRI1 |
| 双孔自适应 | `mesh/verification.json` 与 `mesh/evidence/study.json` | 初始 604 个 TRI2，最终 688 个。第三次求解后达预算，指标为 37.67% |
| 悬臂压电 | `piezo/full/verification.json`、`piezo/verification.json` 和原生接受记录 | 三个工况均用原生求解器完整复算 1660 步，由应用的接受记录服务导出，并在实际 GUI 中比较。时间、末端位移与请求/实加电压对随包基准逐点一致。另有 GUI 回读和导出的 120 步短程记录 |
| 天线在线观察 | `antenna/verification.json`、`antenna/export/` | 120 s 完整运行，6001 个导出采样，尾段 N5 位移峰峰值降低 79.82% |

## 成熟商业软件怎样组织手册

| 软件与版本 | 官方文档的组织顺序 | Range FEA 可以采用的做法 |
|---|---|---|
| Abaqus/CAE，2025 模块参考、2026 入门 | 界面参考先解释窗口、工具箱、视口、导航和拾取。模块参考依次是部件、属性、装配、分析步、相互作用、载荷、网格、优化、作业、草图。独立悬臂教程从模块和模型树出发，按建模、材料和截面、装配、步骤、边界与载荷、网格、作业、结果走完一次计算。结果页依次展示原形、变形和 Mises 应力，并解释状态框。 | 一张图先交代模型树和选取方式。用同一个小模型演示设置、运行与读数，按软件阶段查功能时再给菜单索引。给变形图保留倍率和结果记录。见 [界面参考](https://docs.software.vt.edu/abaqusv2026/English/SIMACAECAERefMap/simacae-m-InterAbq-sb.htm)、[模块参考](https://docs.software.vt.edu/abaqusv2025/English/SIMACAECAERefMap/simacae-m-Mdl-sb.htm)、[悬臂教程目录](https://docs.software.vt.edu/abaqusv2026/English/SIMACAEGSARefMap/simagsa-m-Caebeam-sb.htm)、[结果图 1–3](https://docs.software.vt.edu/abaqusv2026/English/SIMACAEGSARefMap/simagsa-t-caebeamvismod.htm)。 |
| Ansys Mechanical，2026 R1 | 用户指南第 2–5 章依次介绍界面、应用偏好、通用分析流程、分析类型。通用流程串联分析系统、几何或网格、材料、分析设置、载荷、求解和结果。文档集另列对象参考、声学、结构优化、显式动力学、脚本和技术案例。 | 前处理和求解的共用动作各写一次。模态、瞬态、热等类型分别说明新增输入、求解条件和结果量。把按对象查参照和写程序的内容放到附录入口。见 [用户指南目录第 2–5 章](https://ansyshelp.ansys.com/public/Views/Secured/corp/v261/en/wb_sim/ds_Home.html)、[文档集说明](https://ansyshelp.ansys.com/public/Views/Secured/corp/v261/en/ai_sinfo/mech_intro.html)、[对象参考](https://ansyshelp.ansys.com/public/Views/Secured/corp/v261/en/mech_obj/mech_obj.html)。 |
| COMSOL Multiphysics，6.4 | 入门书先讲 Desktop，再做扳手结构和母排多物理场两个案例，其后讲应用构建、高级主题、模型管理、快捷键和文件格式。扳手依次走向导、几何、材料与定义、物理和条件、网格、Study、结果、收敛分析。参考手册则用 Model Builder 节点串起操作，Help Desk 另列安装、后处理和各物理模块。 | 用一个树节点或对象与一个可见状态对应。加密教程先让用户看到基准结果，再看标记、复算和同点比较。共用一页单位和文件格式参考。见 [入门书目录第 3–5 页](https://doc.comsol.com/6.4/doc/com.comsol.help.comsol/IntroductionToCOMSOLMultiphysics.pdf#page=3)、[母排网格与求解第 109–112 页](https://doc.comsol.com/6.4/doc/com.comsol.help.comsol/IntroductionToCOMSOLMultiphysics.pdf#page=112)、[Model Builder 操作顺序](https://doc.comsol.com/6.4/doc/com.comsol.help.comsol/comsol_ref_modeling.19.005.html)、[Help Desk](https://doc.comsol.com/6.4/doc/com.comsol.help.comsol/helpdesk/helpdesk.html)。 |
| SOLIDWORKS Simulation，2026 | 帮助首页提供教程、功能参考、Advisor 和验证入口。静力任务页按创建 Study、材料、约束、载荷、按需定义接触、划分与运行、结果的顺序给出右键路径。网格选项页用表列字段，并用装配图说明同一模型的网格配置。 | 常用任务页以用户目标命名，例如“怎样检查一条受载边”。步骤写明选取对象、入口、单位和成功状态。参数表放在需要查找该参数的位置。见 [帮助入口](https://help.solidworks.com/2026/English/SolidWorks/cworks/IDC_HELP_HELPTOPICS.htm?id=3a9af47aa6c6467ab201a2fd95cd655c)、[静力任务步骤 1–7](https://help.solidworks.com/2026/english/SolidWorks/Cworks/t_Performing_Static_Analysis.htm)、[网格选项与配置示例](https://help.solidworks.com/2026/English/SolidWorks/cworks/c_meshing_options.htm?id=1020b2e31467432c922680cec077446e)。 |

四家都给出了从模型或 Study 到结果的操作链。章节顺序各自服从产品界面、分析类型或具体任务。例如 Abaqus 的悬臂教程在边界和载荷之后划网格，Range FEA 的课堂平面工作流则先在网格里确认面、线和点的实体组，再赋条件。主手册以 Range FEA 的五阶段界面组织通用功能，开篇提供快速入门，完整案例集中在图文教程供连续练习。

## 建议目录与必备内容

| 顺序 | 章节 | 读者完成的事情 |
|---|---|---|
| 0 | 版本、安装与启动 | 确认软件包和可选功能，打开工作区，找到求解器和随包模型。 |
| 1 | 快速入门 | 用无孔框架跑通一次预检、求解、查看和验算。 |
| 2 | Model · 项目、文件与几何 | 保存副本，理解模型树、实体组、单位与选取，从空白草图建立或导入几何。 |
| 3 | Mesh · 网格与质量 | 分二维与体网格选择剖分器和单元，查看边界、尺寸与质量，进入网格敏感性或加密。 |
| 4 | Physics · 材料与物理条件 | 用实体范围核对材料、厚度、截面、边界、初始条件和环境量。 |
| 5 | Study · 分析设置与作业 | 区分物理任务、矩阵求解和作业状态，找到残差、预检和中断恢复入口。 |
| 6 | Results · 后处理与交付 | 读结果量、单位、坐标分量、倍率和作业来源，生成曲线、动画、CSV、报告。 |
| 7 | 可靠计算与可信 Assistant | 从真实失败作业读诊断并审批修复，再用 L 形支架示范从空项目到两次独立求解。 |
| 8 | 自适应网格与工程算例 | 用双孔框架演示基准、局部标记、复算、守恒、停止条件和同点敏感性，另说明孔位筛选如何复核。 |
| 9 | 结构动力学与压电闭环 | 分别用压电悬臂和固定臂根天线核对端口、控制、在线观测和开闭环指标。 |
| 10 | 高级使用与故障排查 | 查找日志、恢复资格、批处理、控制器和外力接入、可复用接口。 |
| 附录 | 版本能力矩阵、参数与索引 | 按单元、分析、平台和后端查范围，按任务、英文命令、文件扩展名和错误查文档。 |

每个操作页给出使用场景、入口、模型或作业前置条件、选取对象、输入单位、点击顺序、结果判据和遇到错误时的下一步。算例附可写的起始输入、预期输出与独立验算依据。高级功能再写适用单元或后端、默认值与参数来源、产物位置和验证状态。截图集中记录界面状态变化，重复按钮和结果不明确的画面用文字解释即可。

## 调研与盘点范围

对照的是可查到正文的厂商选定版本，重点是目录、任务顺序、使用参考和配图。Abaqus 模块目录取 2025 版，入门取 2026 版。SOLIDWORKS 的部分直达链接可能只显示外层页面，调研使用官方帮助的索引正文。Range FEA 操作路径以当前源码、随包文件和既有验收留档交叉核对。本轮是手册设计和功能盘点，正式发布还需在目标发行包上运行教程、补拍界面、核对可选组件与平台差异。
