# Range FEA 课程演示版功能清单

适用于 `codex/coursework-demo`。本机 `main` 上的课程测试使用同一演示快照。现有 Linux 复算对应应用源码 `caaf53f`，验收环境为 Ubuntu 26.04、Qt 6.10.2。按钮使用英文界面名称。 [操作手册](COURSEWORK_DEMO_USER_GUIDE.md) · [桌面与数值验收记录](../rounds/2026-11-07-manual-gui/COURSEWORK_GUI_EXECUTION.md)

## 项目、模型和网格

| 功能 | 入口 | 可用范围与课堂证据 |
| --- | --- | --- |
| 新建、打开、保存、另存、关闭模型 | **File** 或 **Model → Open…** | 支持原生模型和本仓库的典型 `.tmsh`、`.stl` 输入。已实测从空白先绘制几何、保存并重开，以及从梁表面开始配置算例。 |
| 多文档、项目模型目录和冻结快照 | **Model → Documents**、**Project → Project models…**、**Freeze selected document snapshot** | 项目保留稳定文档身份，快照绑定输入。求解、材料和局部编辑操作前核对当前文档和选区。 [项目目录](PROJECT_CATALOG.md) |
| 图元、实体编辑与几何导出 | **Geometry → Draw**、**Geometry**、**File → Export** | 图元包括点、线、三角形、四边形、圆／椭圆、四面体、六面体、圆柱和球。另有变换、实体编辑、撤销／重做和 MSH、RAW、STL 导出。入口覆盖面以当前选中实体为准。 [建模教程](../../src/fea/help/tutorials/en/tutorial_index.md) |
| 材料、实体参数与显示 | **Model → Materials / Geometry / Display** | 材料按选中的实体分配。线、面和体按单元要求填写截面、厚度或材料；可以控制可见性、网格线和实体显示方式。课堂梁已实测材料检查。 |
| 四面体体网格 | **Mesh → Generate tetrahedra** | TetGen 从闭合表面生成体网格。从梁表面导入至体网格已本机彩排。生成前保留输入副本，结果核对单元数量与作用区域。 |
| 受管候选网格 | **Mesh → Mesh candidates** | 查询源、预览候选及审批入口。生成依赖隔离的 Windows Worker，批准时核对源修订。Linux 课堂彩排用 **Generate tetrahedra**。 [原生模型接口](NATIVE_MODEL_OPERATIONS.md) |
| 桌面布局 | 顶部 **Model / Mesh / Physics / Study / Results**，菜单 **Panels** | 可展开或收起树、属性与工具栏，支持主题与窄窗。课堂梁在 960×600 及 150% 缩放下核对过载荷和支承标注。 |

## 物理条件与求解

| 功能 | 入口 | 可用范围与课堂证据 |
| --- | --- | --- |
| 边界、初始和环境条件 | **Physics → Boundary conditions / Initial / Environment** | 以分析类型和选区为前提。已彩排重量载荷、重力和两端零位移支承。支持分量开关、量纲以及适用条件的时程表。**Viewport annotations** 显示当前所选区域的载荷和支承。 |
| 专用结构相互作用 | 原生结构模型与接口 | 线性多点约束、刚体／分布耦合、容差内最近节点 Tie。各类求解的适用范围见结构接口。演示版给出了索松弛案例，面接触、摩擦和材料塑性暂无课程操作流程及验收证据。 [结构相互作用技术说明](../rounds/2026-09-20-structural-foundation/design/TECHNICAL_ROUTE_STAGE4.md) |
| 分析任务和求解设置 | **Study → Analysis setup / Solver settings** | 允许先建模再配置任务。支持任务树、适用的模态和时间参数、线性求解器设置；**Check and solve** 在提交前检查材料、任务和约束。 |
| 原生计算与作业管理 | **Check and solve**、**Study → Jobs**、`fea-solver` | 单模型求解、警告确认、输入快照、进度、日志、取消和结果打开。作业成功以终态及可读结果为准。兼容检查点的续算需要重新核对来源和配置。 [原生求解](NATIVE_MODEL_OPERATIONS.md) · [恢复操作](RECOVERY_OPERATIONS.md) |
| 线弹性结构静力 | **Stress analysis** | 自带三维梁可复算位移与应力。课题另外有梁、杆和二维 TRI3／QUAD4 的独立验证。通用小变形应力路径的材料和单元依任务配置。 [平面应变验证](../rounds/2026-11-18-coursework-plane-strain/README.md) |
| 模态和结构瞬态 | **Modal analysis**、结构动力学配置；**Results → Animation** | 梁的前四阶模态已独立对照，支持按记录读取与振型相位播放。瞬态使用已写出的接受帧。通用结构动力学和原生压电有各自的配置与结果范围。 |
| 轴向几何非线性与索 | 已配置的原生压电杆／混合桁架，脚本 `nonlinear-piezo` | 专门的 TRUSS1 计算随构形更新内力和切线，索按仅受拉律松弛与再拉紧。1 mm 与 100 mm 合成算例已验收。通用连续体大变形暂无本演示版验收。 [非线性基准](../../scripts/benchmark/nonlinear-piezo/README.md) |
| 多物理任务 | **Study → Analysis setup** | 平台另提供导热、辐射换热、不可压流体、流体传热、污染扩散、声学、静电与静磁等任务。课堂验收聚焦结构与压电。组合任务、边界与耦合设置见原有教程。 [平台物理类型](../../src/fea/help/general/en/general_Problem_type.md) · [多物理教程](../../src/fea/help/tutorials/en/tutorial_Multiphysics.md) |

## 压电、闭环与课程基准

| 功能 | 入口 | 可用范围与课堂证据 |
| --- | --- | --- |
| 压电实验配置 | **Physics → Piezo control**，压电工作台 | 绑定当前文档与真实实体、材料、端口、阻尼、模态、激励和控制。可导出当前保存配置的 FE／ROM 算子，或在 **Accepted results** 浏览、导出接受的采样。不同轴向、分层梁、平板和受限实体配方各有验证范围。 [压电交付资料](../rounds/2026-10-12-piezo-delivery/README.md) |
| 无控、LQR、MPC | 已配置压电模型，**Results → Control comparison** 对照 | 已复跑线性悬臂梁三工况。控制对比导入原生接受记录的 CSV，按同通道、同时间网格比较位移 RMS、请求和实际施加电压。 |
| 两自由度非线性 FE 与单模态控制 | `nonlinear-MPC-20-step.rbm`，完整结果包 | 20 步电荷反馈 MPC 可现场复算。6 s 桁架数据包含无控、LQR、MPC 和同输入重放，带 FE 全状态投影和理想电荷观测的不同配方。电压限幅、限速与 ROM 投影独立记录。 [课程基准与证据](../rounds/2026-11-19-coursework-innovations/README.md) |
| 线性化与降阶误差回放 | **Results → More → Coursework studies** 的 1／100 mm 结果 | 同一实际施加电压下显示非线性参考、全阶固定切线及 ROM。另有独立闭环的控制拍比较。 |
| 索事件预测回放 | 同一入口打开 `cable-forecasts.json` | 比较 1／100 mm 扰动，在同一时钟查看位移预测、实际施加电压和索张力。显示的是已校核的预测数据，100 mm 的第 47 步 / 0.47 s 可核对松弛状态。 [验收截图与操作](../rounds/2026-11-07-manual-gui/COURSEWORK_GUI_EXECUTION.md#2026-12-01-索事件课程结果包) |
| 静力目标导向加密 | `goal-oriented-mesh` 原生验证脚本，课程包 **Marked mesh / Plots** | 复算线弹性 TRI3 的原问题及伴随问题。可以切换 Left goal / Right goal，比较标记、目标误差、自由度与累计耗时。离线验证已验收，GUI 播放已生成的证据。 [原生加密验证](../../scripts/benchmark/goal-oriented-mesh/NATIVE_CHECK.md) |
| 参数辨识与弧长法 | `piezo-identification` 和 `truss-arc-length` | 命令行基准。前者辨识合成数据中有效模态刚度、阻尼，后者展示浅桁架越过载荷极限点。 [算法与复算说明](../rounds/2026-11-19-coursework-innovations/README.md) |

## 结果、输出与扩展入口

| 功能 | 入口 | 可用范围与课堂证据 |
| --- | --- | --- |
| 云图与变形 | **Results → Contours** | 位移模长／分量、应力等以当前计算变量为准。可调标量色标、变形与显示设置。原生静力梁的位移云图已彩排。 |
| 剖切、等值面和监测点 | **Results → More**、**Report** | 可查看剖切、等值面、监测点、收敛和求解日志。梁剖切和报告有可见窗口证据；其他显示量取决于当前结果。 |
| 逐帧、模态相位和视频 | **Results → Animation**，时间轴和模态相位菜单 | 已保存记录的定位、播放／暂停、速率、PNG 和 MP4。第四阶模态循环有逐相位画面和编码核验。播放速率与物理时间、模态频率分别显示。 |
| 时序和原生探针 | **Results → Curves**、**More → Native job results** | 原生量按作业、通道和已接受帧查询。可按物理节点 ID 探查位移 XYZ 与模长，导出记录和单位。静力及符合条件的瞬态终帧可定位同一结果云图；较早接受帧可探查／导出。 [原生结果契约](NATIVE_RESULTS.md) |
| 课程包图表与样本 | **Coursework studies → Plots / Samples / Export samples…** | 同一游标联动曲线和样本表，载入时核验同目录源文件的摘要。导出包含单位、课程包及源数据摘要。 |
| 图片、报告、几何和数据导出 | 结果区 **Export**、**Report → Create report**、**File → Export** | 课程链已验证 PNG、MP4、PDF 报告，以及原生和课程 CSV。导出菜单随当前视图和数据来源启用。 |
| Assistant 与受控扩展 | **Assistant**、原生工作流、CLI／SDK | 启用相应构建及运行环境后，可查模型、预览方案、审批、发起原生求解、检查结果和复算。外部供应商和自动修复不在本演示版的离线课堂验收内。 [Agent 操作](AGENT_OPERATIONS.md) · [扩展 SDK](EXTENSION_SDK.md) |
| 结果核验与数值修正提案 | 受控轴向压电 Agent 接口 | 限定在支持的原生接受轨迹，读取平衡、本构与数值诊断，并可按操作契约提交半步长候选。候选应用需要人工批准，完整残差驱动修复路线仍以专项验收为准。 [轴向压电核验与候选](AGENT_OPERATIONS.md#31-原生压电实验-agent-接口) · [修复路线](../rounds/2026-11-07-residual-repair/README.md) |

实时课程路径为静力梁和 20 步电荷反馈 MPC。完整六秒控制曲线、事件预测与静力加密按结果包演示。`codex/coursework-gui` 上继续验收事件 MPC 闭环性能、四自由度两模态选基及瞬态网格／时步预算，课堂快照的验收范围保持为上表。[课程操作顺序和验收指标](COURSEWORK_DEMO_USER_GUIDE.md)
