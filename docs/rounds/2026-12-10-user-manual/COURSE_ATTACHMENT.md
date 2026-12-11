# Range FEA 使用手册

12 月 11 日修订的 [Range FEA 工程算例指南](../../reference/technical-manual/) 采用单册工程报告版式，并补足前四个算例从空白建模到后处理的步骤。本页保留 12 月 10 日课程图文稿。

<p class="subtitle">计算力学实践 · 课程提交附件</p>

本手册使用随包模型演示一次静力分析，以及三个进阶任务：用 Assistant 修复失败作业、在双孔框架上做局部自适应加密、比较压电悬臂的无控与闭环响应。

<figure class="cover-image"><img src="figures/F01.png" alt="Range FEA 五阶段导航、无孔框架模型树、画布与几何属性"><figcaption>图 1　五阶段工作区。左侧选择模型和实体组，中间核对位置，右侧查看或修改当前对象。</figcaption></figure>

| 任务 | 打开的模型或工程 | PDF 页码 |
|---|---|---:|
| 首次静力求解 | `00-baseline-frame.rbm` | 2–3 |
| 智能体修复柱脚与 L 形支架附例 | `frame-repair-practice.rbm` | 4–7 |
| 双孔框架局部自适应 | `08-gmsh-adaptive-seed-A.rbm` | 8–9 |
| 压电悬臂闭环对比 | `cantilever-none.rbm`、`cantilever-LQR.rbm`、`cantilever-MPC.rbm` | 10–13 |
| 固定臂根天线附例 | `antenna-ringdown.rcontrol` | 14–15 |

从提交包的 `models/` 取文件。每项练习先复制模型到有写权限的目录，再从 **Model → Open…** 打开副本。每个工况单独保存。本文保留界面英文标签，截图取自 Range FEA 1.3.0 Linux 课程构建，采集日期为 2026-12-10。

<!-- page -->

## 1　核对无孔框架的模型输入

1. 打开 `00-baseline-frame.rbm`。在画布底部点 **Fit**，用 **Mesh** 显示网格。该模型用 617 个六节点平面应力三角单元（TRI2）。
2. 在树中展开 **Surfaces**，选 **Connected concrete frame**。到 **Model → Geometry** 确认面厚 0.001 m。到 **Physics → Materials** 核对弹性模量 3.0 × 10¹⁰ Pa、泊松比 0.2。
3. 切到 **Physics → Boundary conditions**。展开 **Lines**，按 Ctrl 依次点 **Foot 1**、**Foot 2**、**Foot 3**，选右栏 **Displacement**，确认 **Applied to** 中列出三处柱脚，X、Y、Z 均为 0 m。
4. 单选 **Cabinet 1 | 210 N**，点 **Force**。Y 分量为 −70 N，当前组有三条线单元，故该段合力为 −210 N。四段合计 −840 N。在 **Environment** 选框架面，核对 Y 向重力 −9.81 m/s²。

<figure><img src="figures/F05.png" alt="受载边选中，右栏确认 Y 分量每条线单元 −70 N 和三条线单元"><figcaption>图 2　逐条核对载荷作用范围和方向。右栏的 <b>Force</b> 按线单元计，树上的 210 N 是该段合力。</figcaption></figure>

<div class="trio">
<figure><img src="figures/F02.png" alt="无孔框架的网格显示"><figcaption>网格与实体分组</figcaption></figure>
<figure><img src="figures/F03.png" alt="选中框架面后的材料参数"><figcaption>面材料</figcaption></figure>
<figure><img src="figures/F04.png" alt="三个柱脚线组的零位移分量"><figcaption>柱脚约束</figcaption></figure>
</div>

<!-- page -->

## 1　提交作业并读出结果

5. 点 **Study → Check and solve**。本例预检提示缺少热膨胀系数。结合本例只有机械载荷、自重且没有温差载荷的设置审阅该警告，然后点 **Start solver**。
6. 在作业监视器确认 **Succeeded** 和退出码 0，记录作业号。关闭监视器，进入 **Results → Contours**，选 **Displacement – Vector [3]**。二维正视图可用画布底部 **Z**。色标对应位移模长。此次计算最大值为 0.949283 mm。
7. 到 **Results → Reliability** 确认该作业结果身份显示 **Verified**。本例用结果文件另外验算静力平衡。三柱脚合计竖向反力为 +1203.000 N，与 −840 N 的机柜载荷和 −363 N 的自重平衡。记下作业号、结果量、单位和验算方式。

<figure><img src="figures/F08.png" alt="无孔框架位移模长云图，色标单位 m，最大值 0.000949283 m"><figcaption>图 3　作业 2026121011190001 的位移模长。支反力校核取该作业的结果文件，<b>Reliability</b> 页面另记录结果身份。</figcaption></figure>

<div class="trio">
<figure><img src="figures/F06.png" alt="分析预检与材料热膨胀系数提醒"><figcaption>预检</figcaption></figure>
<figure><img src="figures/F07.png" alt="无孔模型的运行中作业监视器"><figcaption>原生作业监视器</figcaption></figure>
<figure><img src="figures/F09.png" alt="Reliability 页中的作业与结果身份"><figcaption>结果身份</figcaption></figure>
</div>

<!-- page -->

## 2　诊断一个失败的静力作业

**目标**　找到缺失的柱脚约束，通过修改预览、两次人工确认及复算，检查修复是否生效。

1. 打开 `frame-repair-practice.rbm` 副本。三个柱脚合在点组 **Clamped feet (y = 0)**，预置了未固支的练习状态。本轮使用 DeepSeek V4 Pro 和本机有限元求解器。在 **File → Application settings → Agent** 配置可用模型。进行本题时保持 **Allow automatic changes** 未勾选，逐次检查并批准操作。
2. 点 **Study → Check and solve → Start solver**。审阅预检中的热膨胀系数警告。该练习的 CG 迭代无法达到残差门限，作业监视器显示 **Failed**。
3. 在 **Job monitor** 点 **Repair with Assistant**。核对草稿中的作业号和当前文档后发送。查看智能体读取的求解日志和点组。如果询问支承形式，本题选 **Fix X, Y, and Z (full clamp)**。

<figure class="narrow"><img src="figures/A01.png" alt="本轮真实失败作业监视器头部，显示 Failed 和退出码 1"><img src="figures/A01-action.png" alt="失败作业监视器底部的 Repair with Assistant"><figcaption>图 4　失败作业 2026121011200001 的窗口局部。终态日志给出 CG 残差 1.52715 × 10⁹，门限 6.8177 × 10⁻⁸。</figcaption></figure>

<figure class="small"><img src="figures/A02.png" alt="智能体诊断与固定方式选项"><figcaption>图 5　确认题目给定的三向固支。</figcaption></figure>

<!-- page -->

## 2　检查修改范围并批准复算

4. 核对诊断应指向柱脚点组的 51 个节点。热膨胀系数是本例独立的材料提醒。展开 **Review proposed change**，确认命令是 `entity.boundary.set`。若卡片把分量概括为 **Structured data; see task description**，回到对话核对拟修改的文档、**Clamped feet (y = 0)** 点组和 XYZ 零位移，单位为 m。
5. 点第一张卡片的 **Apply**，接受边界条件修改。如果出现 **Request failed**，先核对模型状态，再在同一对话重述任务。可输入「只给当前模型的 Clamped feet (y = 0) 点组设置 X、Y、Z 三个零位移，单位 m。先显示修改预览。」核对建议中的文档和组标识。
6. 到 **Physics → Boundary conditions** 选柱脚点组并打开 **Displacement**，确认 X、Y、Z 均为 0 m。返回 Assistant 查看单独的复算预览，确认文档和本次警告，再点第二张 **Apply**。记录新的作业号。在 **Study → Jobs → Document FE output** 选择该作业并打开 **Job monitor**。

<figure class="narrow"><img src="figures/A03.png" alt="实际边界条件的修改预览和批准按钮"><figcaption>图 6　首次审批，确认边界条件修改。</figcaption></figure>

<figure><img src="figures/A03-rerun.png" alt="三个柱脚出现固支箭头，智能体显示 analysis.run 的独立批准卡"><figcaption>图 6a　第二次审批。画布显示三处 XYZ 零位移约束，右侧卡片将提交新作业。</figcaption></figure>

<!-- page -->

## 2　验证修复后的作业与结果

7. 在新作业的监视器确认 **Succeeded** 和退出码 0。本轮的复算作业是 **2026121011230001**。与初次失败作业相比，冻结输入修订从 2 更新到 3，求解未知数由 65,726 减至 65,624。
8. 在 **Results → Contours** 选位移模长，读到色标最大值约 0.786336 mm。回到 **Physics → Boundary conditions**，核对柱脚点组的三个零位移分量。此算例用于修复演示，模型和工况与第 1 章无孔框架分别核对。

<figure><img src="figures/A04.png" alt="修复后成功作业的位移云图及色标"><figcaption>图 6b　复算后显示的位移场。保留作业号，便于在 <b>Study → Jobs</b> 查回输入修订和求解日志。</figcaption></figure>

<figure class="narrow"><img src="figures/A04-job.png" alt="修复后作业 Succeeded，退出码 0"><figcaption>图 6c　同一复算作业的终态。</figcaption></figure>

<!-- page -->

## 2　附例：从空项目建模并对内角复算

1. 在空项目打开 **Assistant**。说明先计算粗网格，并要求显示本次原生作业的应力场。

> 建立 L 形平面应力支架。按顺序输入轮廓顶点 (0,0)、(40,0)、(40,80)、(120,80)、(120,120)、(0,120)，单位 mm。厚 5 mm，钢材弹性模量 210 GPa、泊松比 0.3、密度 7850 kg/m³。固定底边，在 (120,120) mm 施加向下 1000 N 集中力。以 15 mm 为目标边长生成 TRI1 粗网格，求解并显示 von Mises 应力。

2. 查看并批准粗网格方案，核对真实作业终态。从同一会话查询结果。随后明确要求「保留原模型、约束和载荷，在 (40,80) mm 的凹角附近做一次局部细化，先给预览，并比较 (120,80) mm 同一点的位移模长」。
3. 审批局部细化时核对物理中心、半径和独立目标模型。此次由 90 个 TRI1 细化到 218 个，半径约 40.19 mm。粗网格作业 2026121011280001 与细化作业 2026121011310001 都成功。在同一参考点，位移模长由约 0.18131 变为 0.19799 mm。尖角应力峰值随细化变化，报告时保留网格和读数位置。

<div class="pair">
<figure><img src="figures/A05.png" alt="L 形支架粗网格原生作业显示应力云图"><figcaption>粗网格，90 个 TRI1。</figcaption></figure>
<figure><img src="figures/A06.png" alt="同一支架的局部细化作业与同点结果"><figcaption>局部细化，218 个 TRI1。</figcaption></figure>
</div>

云图视口将结果作为独立文档打开，并提示该视口的输入关联未核验。作业与输入及结果文件的校验状态在 **Study → Jobs** 中分别核对。

<!-- page -->

## 3　对双孔框架运行局部自适应加密

**目标**　在同一个开孔方案上比较三层网格，记录标记位置、停止原因和固定测点的位移。

1. 打开 `08-gmsh-adaptive-seed-A.rbm`。在 **Mesh** 中显示边线，确认两个孔和原始 604 个 TRI2 面单元。文件已包含曲边定义，可直接进入加密。
2. 点 **Mesh → Adaptive refinement**。在 **Adaptive target** 输入 **20%**，点 **Start adaptive**。从未求解过的输入开始时，软件先算基准网格。
3. 观察网格预览。灰线为当前网格，蓝色斜线表示由局部平衡残差选中的单元。标记集累计覆盖 50% 的估计误差能量。共享边的相容性要求可能使相邻单元一并细分。

<figure class="compact"><img src="figures/R01.png" alt="自适应加密窗口输入 20% 目标"><figcaption>图 7a　输入目标并开始加密。</figcaption></figure>

<figure class="narrow"><img src="figures/R02.png" alt="自适应加密正在运行，预览中蓝色斜线标出首轮单元"><figcaption>图 7b　基准网格的局部标记。结果表保留固定测点的坐标。</figcaption></figure>

<!-- page -->

## 3　检查加密结果和停止原因

4. 等待求解停止。在同一坐标（3.064059, 3.607435）m 比较带符号的 Y 向位移。表中读数来自本次计算。

| 网格 | TRI2 面单元数 | 能量归一化残差指标 | 固定测点 Uy（mm） |
|---|---:|---:|---:|
| 基准 | 604 | 51.22% | −0.941019 |
| 第 1 轮 | 636 | 47.57% | −0.944400 |
| 第 2 轮 | 688 | 37.67% | −0.947097 |

5. 本例在三次求解预算用完时停止，界面显示 **The refinement budget has been reached**。20% 的目标尚未达到。最后一层仍可显示下一轮候选标记，本次只完成表中的三次求解。点 **Open latest result** 打开最后一次成功复算的场结果。报出指标及测点位移的变化，位移精度用更细网格的同点结果核对。

<figure class="narrow"><img src="figures/R03.png" alt="三次求解预算耗尽，已有 688 个 TRI2 和 37.67% 指标，可打开最新结果"><figcaption>图 8　达到预算后的结果窗口。最后两轮的 Uy 相差约 0.00270 mm。<b>Open latest result</b> 仍可打开已求出的场。</figcaption></figure>

<!-- page -->

## 4　检查压电悬臂的器件与控制设置

**目标**　让三份模型在同一激励和时间范围内计算，比较末端 Z 位移和实际驱动电压。

1. 打开 `cantilever-MPC.rbm`。选择悬臂后点 **Physics → Piezo control → Edit experiment…**。
2. 在 **Sensors / electrodes / supports** 核对 `drive` 为作动电极，`sense` 为传感电极。节点 1 的 UX、UZ、RY 为零。用其他两份模型重复检查。比较时固定边界、装置、外激励和采样时间。
3. 切到 **Controllers / state source**，检查 MPC 使用 **Simulation full FE state projection**。FE 步长为 0.2 ms，控制每 50 个 FE 步更新一次，即 10 ms。MPC 预测 20 个控制周期，使用 5 个独立控制量。

<figure><img src="figures/P01.png" alt="压电悬臂的传感、电极与支承页，显示 drive、sense 和节点 1 的三个约束"><figcaption>图 9　作动、传感电极和固定端。用模型树名称和右栏确认当前配方。</figcaption></figure>

<!-- page -->

## 4　运行保存的试验并导出记录

4. 对三份示例分别点 **Run saved**。预检列出当前模型、FE 步数、步长和控制器。检查完成后点 **Confirm run and displayed warnings**。若更改过配方，先点 **Preview experiment**，检查差异并确认，再提交新作业。
5. 等待作业完成。进入 **Accepted results**，用 **Open native result / accepted records…** 选择这次运行的接受记录，以 **Export CSV…** 分别保存无控、LQR 和 MPC 的结果。完整 GUI 历史可以包含初值 `t = 0`。登记导出文件、对应的控制器，以及首末时间点。

<figure><img src="figures/P02.png" alt="MPC 控制设置及全阶有限元仿真状态来源"><figcaption>图 10a　控制频率、预测窗口与仿真状态来源。</figcaption></figure>

<figure class="small"><img src="figures/P02-run.png" alt="MPC 的原生试验预检，显示 1660 个 FE 步、0.2 ms 步长与确认提交按钮"><figcaption>图 10b　提交保存的试验。本例完整记录覆盖 0.332 s。</figcaption></figure>

<!-- page -->

## 4　比较同一时间窗的位移与实际电压

6. 返回 **Results → Control comparison**。依次点 **Import Baseline CSV…**、**Import LQR CSV…**、**Import MPC CSV…**，选择对应工况的结果。也可从提交包 `data/piezo-full/` 直接导入本轮复算的三份完整 CSV。
7. 在 **Common displacement channel** 选 `node:5:displacement:Z`。用 **Linked plots** 检查上方的位移曲线、下方 MPC 的指令与实加电压。用 **All paired samples** 查看逐点值，核对时间、位移单位及测点。若导出的曲线含 `t = 0`，记录该额外样本，或从配对表导出数据后对 `t > 0` 的共同时间点计算 RMS，复核下表的统计口径。

| 工况 | 末端 Z 向位移 RMS（mm） | 相对无控降幅 | 实加电压绝对峰值（V） |
|---|---:|---:|---:|
| 无控 | 0.684757 | 基准 | 0 |
| LQR | 0.478869 | 30.07% | 95.158 |
| MPC | 0.446974 | 34.73% | 100.000 |

<figure><img src="figures/P03.png" alt="本轮完整复算的三工况位移 RMS 对比及 MPC 实际驱动电压"><figcaption>图 11　将本轮原生求解器生成的三个完整记录导入实际 GUI。统计窗口为 0.0002–0.332 s，共 1660 个接受步。</figcaption></figure>

本例的闭环指标属于全阶有限元响应、给定激励和仿真状态反馈条件。比较其他方案时，沿用同一时间窗，并随位移记录对应的电压、限幅和反馈来源。

<!-- page -->

## 4　用短程复算核对输出通道

本轮用三个相同的模型另做 120 个接受步的短程复算，从 GUI 读回并导出接受记录。0.0002–0.024 s 内，末端 Z 向位移、指令电压及实加电压均与完整时程的对应前缀逐点一致。短窗主要覆盖初始响应，三组位移 RMS 分别为 0.754928、0.756686 和 0.756928 mm。评价给定工况的振动衰减时采用上页的完整时间窗。

<figure><img src="figures/P03-short.png" alt="本轮实际复算 120 个接受步的配对曲线及电压"><figcaption>图 12　本轮短程接受记录的对比。电压图保留限幅后的实际输入，位移 RMS 随所选统计时间窗而变。</figcaption></figure>

<figure class="small"><img src="figures/P04.png" alt="工作台已读取的 MPC 短程接受记录和导出按钮"><figcaption>图 12a　从核验的接受记录导出短程样本。</figcaption></figure>

<!-- page -->

## 附例　固定臂根天线的在线观测

1. 在主窗口打开 `antenna.rbm`，选中该文档，点 **Physics → Control workbench…**。切换 **Arm and attachments**，定位小臂固定端 N6648，核对窗口当前模型与修订。
2. 在工作台用 **Open project or model…** 打开 `antenna-ringdown.rcontrol`。检查 **Setup** 中作动杆 E257、E427，测量杆 E697、E832，结构解为 **Full FE tangent**。检查 **Load** 和 **Controller** 保存的敲击、反馈及电压限制。
3. 点 **Run**。在 **Scope** 中选 **Observed displacement**、节点 N19 和方向 `1, 0, 1`，再选择 **Sensor strain**、E832。运行中切换观测位置时，曲线从仿真零时刻显示到当前接受的时刻。

<div class="pair">
<figure><img src="figures/C01.png" alt="从 Range 模型进入工作台，显示臂根及连接构件"><figcaption>附图 1　文档绑定、构件与固定端。</figcaption></figure>
<figure><img src="figures/C02.png" alt="固定臂根天线 120 秒预设、双执行杆和测量杆设置"><figcaption>附图 2　双杆全阶工况的 Setup。</figcaption></figure>
</div>

<figure class="narrow"><img src="figures/C03.png" alt="计算进行中，画面显示 N19 方向位移和 E832 应变"><figcaption>附图 3　运行中查看 N19 投影位移和 E832 应变。</figcaption></figure>

<!-- page -->

## 附例　读取尾段响应并导出

4. 计算完成后在上图选择 N5、方向 Z。完成摘要中的尾段峰峰值为最后 30 s 内最大位移减最小位移。此次 120 s 双杆试算得 **0.443221 mm → 0.089442 mm**，降幅 79.82%。同一试验全程的前网面形误差 RMS 从 0.015953 升至 0.329068 µm。两个量分别对应一个节点的尾段运动与整面的全程变形。
5. 用 **Save project…** 保存工况，用 **Export traces…** 和 **Export receipt…** 分别导出时程与作业收据。共享数据时附上同一节点、方向和时间窗的定义。导出曲线按 0.02 s 间隔采样，完成摘要使用所有接受步，因此从 CSV 求得的峰峰值可能有微小差异。

<figure><img src="figures/C04.png" alt="天线完整 120 秒运行结果，N5 位移及 E427 作动电压"><figcaption>附图 4　N5 全时程和 E427 实际施加的端电压。尾段读数取 90–120 s。</figcaption></figure>

<figure class="small"><img src="figures/C05.png" alt="三个实际导出按钮 Save project、Export traces、Export receipt"><figcaption>附图 5　保存工程、时程和收据。</figcaption></figure>
