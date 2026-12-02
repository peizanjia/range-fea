# 当前文档控制与原生结果

接口版本：range.native-results/v1、range.workflow/v1、range.host/v1。实际验收状态见 workflow_delivery_plan.json 与 WF-03/WF-04 证据，接口存在和测试注册不代表验收通过。

## 文档来源与批准

在 Dynamics & control → Experiment 打开工作区，选择支持文档，点击 **Use current document snapshot**。可信宿主冻结接受态并登记不可变副本，不用模板替代文档。来源显示版本、模型/manifest SHA、物理节点和全局端口。重开工作区恢复登记列表；旧 GUI 实例仍过期，不自动获得新实例批准。

首版支持以下矩阵，超范围时返回具体字段、诊断代码与原因，不回退模板。

| 来源 | 支持范围 |
| --- | --- |
| 四杆链 | 5 节点、4 TRUSS1、6 POINT；全局 X 共线连通，根 XYZ 固定、全链 Y/Z 固定 |
| 平面梁 | 2 节点、1 BEAM1、2 POINT；全局 +X、局部 Y 对齐全局 Y；根六自由度固定，末端仅 UY/RZ 自由 |
| 材料/截面 | 常量 solid E/rho/nu；正杆面积；梁正 A/Iy/Iz/J/Wy/Wz/Wt，后者用于真实应力恢复 |
| 动力学 | Stress-only、consistent mass、Newmark gamma=.5/beta=.25，Rayleigh alpha/beta=0、无 modal ratios |
| 初态/端口 | 声明的常量 IC；末端全局 X（杆）或 Y（梁）的 nodal force N、velocity m/s |

Fresh source 拒绝保存的位移/转角/速度/角速度结果，初态来自 IC。实际 force 限制 ±1e6 N，独立参考同限幅。全零初态可成功；被动末能量零时比值为 null，表示不可定义。

配置和 fresh run 的批准前、批准返回后均核 runtime 身份、持久版本、SHA、草稿和持久化可用性。提交后 A 不受 B 编辑或来源关闭影响。Resume 固定原接受结果，不要求原 GUI 仍打开。

```python
source = client.register_model_source(catalog_root, snapshot_ref)
preview = client.preview("workflow.configure", {
    "sourceId": source["sourceId"], "dt": 0.005, "steps": 40, "targetDamping": 0.1})
# 可信宿主取得授权后才调用 approve/execute。
job = client.execute(preview, client.approve(preview))
```

snapshot_ref 只含 projectId、persistentDocumentId、sourceRevision、modelSha256、instanceRef。文件/进程拥有者 SDK 显式提供目录；产品 Agent 不接受任意路径、注册文件或自批。登记已发生但审计失败返回 SOURCE_REGISTERED_AUDIT_FAILED 和已存在 sourceId；重开后先查询列表再重试。

## 真实 FE 数据

普通作业使用 host `native.result.catalog/channels/series/summary.query`；工作区使用 `result.catalog/channels/series/summary.query` 和 active/passive mode。模型工具为 native_result_query、workflow_native_result。只接受登记 job/artifact/channel 身份，不接受路径。

| 操作 | 内容 |
| --- | --- |
| catalog | 实际幀、来源、输入/控制/runtime 哈希、analysis、验证范围、分页历史 proof |
| channels | 稳定 node:physicalId:quantity:axis、全局轴、变量/单位，缺量不补零 |
| series | channelId、分页 recordNo/timeS/value/originKind/origin/historyProof |
| summary | 同一实际样本的 min/max/mean/RMS |

页面上限 **200**，参数 offset/limit 或 cursor。游标固定 artifact/generation；每次核 manifest、terminal MODEL、全部幀和已知祖先，不只请求页。OutputFrequency 缺步保持稀疏，不补计划时间或插值；静态/模态不能当时程。平移与角量单位分别 m、m/s、m/s²、rad、rad/s、rad/s²。无旋转 DOF 的杆节点没有角通道。

Live 只读 solver 接受事务后发布的完整 MODEL 幀，不读 partial journal 尾行。自动来源等待首幀、跟随 generation，分页中固定快照，成功后转 immutable manifest。显式 artifactId 保持固定；Hold 冻结显示而求解/采集继续。

produced 为当前 job 产生；reused-history 保留原 job/source/runtime、原/复制幀 SHA 和祖先 proof。旧结果没有 manifest 时 legacy-history-unattributed 原来源 null，验证只覆盖捕获 restart 输入和复制字节。已有祖先校验失败不能降级 legacy；跨 session 首次捕获范围 captured-source-input，不宣称具有旧作业账本证明。

## 静力延拓接受记录

`fea-solver --continuation-output` 的运行目录保存冻结输入 `source.ram` 或 `source.rbm`、`run.json`、`accepted.json` 和 `points/`。这些文件构成静力路径独立的 CLI 读取入口。[运行设置与复算](NATIVE_MODEL_OPERATIONS.md#静力弧长延拓-cli)

| 文件 | 读取内容 |
| --- | --- |
| `run.json` | 运行 ID、源 MODEL 文件名及 SHA-256、求解器 SHA-256 和冻结参数 |
| `accepted.json` | 当前接受序号、点子目录及对应 `point.json` 的字节摘要 |
| `points/<dir>/point.json` | 接受序号、无量纲累积弧长与本步增量、带符号载荷因子、自由度平衡残差（N）、校正次数、MODEL 和检查点摘要、上一点指针 |
| `points/<dir>/model.rbm` | 独立可打开的位移、内力和带符号轴向应力。原模型记录参考载荷，实际施加载荷为参考载荷乘以点记录中的载荷因子。支承净反力为约束自由度的内力减去实际施加载荷 |
| `points/<dir>/accepted.arc` | 求解器续算用的接受状态与过渡所需数据 |

读取从 `accepted.json` 开始，沿 `previous` 查到序号 0。新点的 MODEL 读回通过后才更新接受指针。续算逐点复核链与摘要，并重建末点和直接前驱的力学状态。路径查询使用无量纲弧长坐标。GUI 结果目录接入前，可单独打开已登记的点 MODEL 查看云图。

应用库 `RNativeResultBroker` 可为到达冻结目标的运行发布 `native-static-continuation.manifest.json`。作业提交方提供预置运行 ID、输入快照摘要和求解器可执行文件摘要。发布前从冻结模型恢复每个检查点，核对上一点、弧长、带符号载荷因子、平衡残差和 MODEL 的机械场。目录分页返回序号、坐标和点／MODEL 摘要，指定点读取同时核对作业、清单和这两份工件。运行回执、检查点和 MODEL 有合计 1 GiB 的读取上限，每页最多 200 点。

## GUI、SDK、扩展

Workflow FE output 展示实际 active/passive 幀；Document FE output 展示普通文档作业。曲线、表格、summary、冻结 CSV 使用同一 broker。CSV 每行保留身份、单位、范围、来源及逐幀 origin/historyProof，分页后的历史不丢来源。

在 **Document FE output** 选择已完成作业和物理节点，点击 **Probe displacement**，再从已持久化的记录中选择一帧。**Show frame** 将该帧打开为独立结果文档并定位同一个节点。结果面板、冻结 CSV 的 `nodalProbe` 和文档描述符的 `verifiedFrame` 都保留记录号、MODEL SHA-256 和来源。显示场是相邻实体组的位移模长，探针还保留带符号的全局 XYZ 分量，单位为 m。

对于已完成且通过校验的结构静力作业，在探针量下拉框选择应力分量或 von Mises，输入正整数物理单元 ID，再点 **Probe stress**。**Show frame** 在该记录上显示单元所属结构组的标量场并定位单元。**Hold snapshot** 冻结显示与导出。结果面板、色标拾取和 CSV 保留同一存储值及其符号，单位为 Pa。CSV 来源的 `elementProbe` 还包含物理单元和组 ID、全局坐标中的单元中心及应力坐标系。

单元探针读取求解器存储的单元标量。普通平面单元应力用单元局部轴，`localAxesXYZ` 按局部 X、Y、Z 排列各轴的全局方向向量。轴对称分量依次使用径向、轴向和环向，体单元分量用全局轴，von Mises 为不变量。平面应力的 σzz 是本构零值，表面单元的 XZ、YZ 剪应力分量不可查询。积分点场、杆梁应力和瞬态应力各有独立的支持范围。

当前 **Show frame** 绘制 TRI3、QUAD4、TETRA4。四面体使用已有外表面可见性规则。QUAD9 等其他单元仍可读出和导出存储的应力，视口按钮禁用。所选表面单元使用轮廓高亮，保留单元填色。

求解器的 `.range-runs` 目录保留作业输入和结果证据。编辑打开的结果文档后，保存时请选择该目录之外的位置。

Host `native.result.element.query` 接收 `jobId`、`artifactId`、`elementPhysicalId`、`variableId` 及可选 `recordNo`。`native.result.display` 接收 `jobId`、`artifactId`、`channelId` 以及可选的持久化 `recordNo`，单元通道格式为 `element:<物理单元ID>:<变量ID>`，例如 `element:1:var-stress_z`。指定记录时还可一并传入 `expectedModelSha256` 和 `expectedManifestSha256`，结果面板会使用冻结快照的这两个值。Host 校验失败会报告原因。终帧入口包括 **Show terminal result field**、只传作业／工件／通道的 `native_result_display` 和 `native.result.open(jobId, expectedSHA)`。

Agent 可先用 `native_result_query` 的 `catalog` 分页找到 `recordNo`，再用 `nodal` 或 `element` 查询该帧。两种探针均要求登记的 `jobId` 和 `artifactId`，省略 `recordNo` 时读终帧。`nodal` 可提供 `nodePhysicalId`，`element` 必须提供 `elementPhysicalId` 和应力 `variableId`。要定位到指定帧的独立视口文档，使用探针返回的 `displayArguments` 调用 `native_result_display`，整体传入记录号和两个摘要。未知作业或工件、缺失帧及不匹配的摘要返回明确拒绝。只读 Agent 的探针仍受任务开始时固定的作业范围约束，显示字段需要具备打开结果的任务模式。

```python
catalog = client.native_result(job_id, mode="passive", limit=1)
channels = client.native_result(job_id, "channels", mode="passive", limit=200)
history = client.native_series(job_id, channels["channels"][0]["channelId"], mode="passive")
from range_workflow import compare_native_series
comparison = compare_native_series(active_history, passive_history)
```

比较只允许同模型 SHA、物理通道、单位、全局轴和实际时间网格，无隐式变换。NativeResultsClient(executable, manifest, expected_sha) 是文件作用域 SDK，不单凭调用方 DTO 宣称 GUI job 成功；工作区另查成功状态和工件账本。

Extensions 可选真实 active/passive FE，provenance 为 jobId/mode/artifactId/channelId。服务在绑定、执行前后重验源，保存 manifest SHA、逐幀来源摘要、范围和固定 bundle/runtime。Independent reference/caller-supplied 保留兼容入口与 sourceKind，不改名为 FE。旧结果可读；缺新证明的旧 template resume 明确 SOURCE_REFERENCE_UNAVAILABLE，需重算，不造模板哈希。

SDK/CLI 随安装发布。可信扩展仍为开发者模式，不新增 OS 隔离或跨崩溃恢复承诺；后续 WF-05/WF-10/WF-11/WF-12 范围独立。
