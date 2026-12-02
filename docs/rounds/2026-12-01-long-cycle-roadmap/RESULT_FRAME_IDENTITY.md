# M1.1 原生结果的帧身份

## 节点位移

此前的探针和 CSV 已可读取较早的持久化记录，桌面场视图只打开终帧。本轮将指定记录接入独立结果文档。Host 以登记作业、工件、清单 SHA-256、记录号和 MODEL SHA-256 解析帧。视图从实际校验过的副本解码，有回调时再校验来源链。已接受文档的 `verifiedFrame` 描述符保存作业、原始修订、时间及历史证明。[原生结果操作](../../reference/NATIVE_RESULTS.md)

| 冻结样例 | 物理节点 | 记录号 | 时间 (s) | 全局 Uy (mm) |
| --- | ---: | ---: | ---: | ---: |
| A · 梁自由振动 | 117 | 12 | 0.15 | −4.1642667 |
| B · 梁静止初态 | 117 | 12 | 0.15 | 0 |
| A · 梁自由振动终帧 | 117 | 120 | 1.50 | +2.2922487 |

两个输入均命名为 `shared.rbm`，使用同一物理节点 ID。逐帧原生读回每个作业 10 帧。视口显示位移模长，探针与 CSV 来源保留同一帧的带符号 XYZ。测试根据物理节点、帧号和哈希比较结果，能区分同名模型和不同时间帧。[真实作业与导出回归](../../../src/fea/tests/tst_gui_model_operations.cpp)

桌面保存从求解器 `.range-runs` 工件引导到另存。回归核对编号 MODEL 与逻辑 LINK 的保存请求均拒绝，单独副本路径可取得写入许可。重启复制的记录继续携带祖先来源。发布回调期间祖先失效会留下可查的不确定打开状态。[历史与回调回归](../../../src/fea/tests/tst_native_job_registry.cpp)

Linux Release 的模型操作、原生结果部件、Host 上下文、项目会话和结果 Broker 共 5 组 CTest 通过。另通过两项原生作业回归，覆盖源文档关闭后的读回及重启历史。当 A 切至 B 再切回 A 时，视口模型、探针和冻结 CSV 对应同一节点及持久化帧。不存在的帧、跨作业工件、错误摘要和改写的清单均在选择文档前被拒绝。

本机证据位于 `artifacts/range-fea-roadmap-20261201/m1-1-result-identity/`。其中 `verification.json` 保存独立原生读回、时间及哈希，`gui-exact-frame.log`、`gui-restart-history.log` 和 `desktop-regression.junit.xml` 保存实际回归。

## 单元应力

使用同名的三个 QUAD4 膜条作业。材料取 E = 200 GPa、ν = 0.25、α = 12 × 10⁻⁶ K⁻¹，轴向自由且横向应变受限。两组温差和两种平面假设给出物理单元 1 的局部 σzz 对照。求解器材料与平面应变计算见[解析验收](PLANE_STRAIN_VALIDATION.md)。

| 静力作业 | 温差 (K) | 独立参考 σzz (MPa) | 原生帧 |
| --- | ---: | ---: | ---: |
| 平面应变，加热 | +50 | −160 | 0 |
| 平面应力，加热 | +50 | 0 | 0 |
| 平面应变，降温 | −50 | +160 | 0 |

以 160 Pa 为解析容差。每个作业从原生求解、持久化 MODEL、GUI 探针到色标拾取和冻结 CSV，比较同一个物理单元的应力数值、符号、Pa、局部轴及帧身份。探针、色标拾取和 CSV 回读的存储值精确相等。来源核对作业 ID、工件 ID、输入摘要、清单摘要和 MODEL 摘要。[真实作业回归](../../../src/fea/tests/tst_gui_model_operations.cpp)

错工件、错摘要、缺失物理单元及未存储的面外剪应力会被拒绝。用户编辑物理 ID 后旧视口入口失效，迟到的应力回复不会覆盖新数量或新作业。QUAD9 的真实原生应力仍可查询和导出，当前渲染器无对应绘制路径，视口请求在打开文档前拒绝。选中带单元标量的已绘制单元使用轮廓高亮。[结果操作手册](../../reference/NATIVE_RESULTS.md)

Linux Release 的模型操作、原生结果部件、Host 上下文、项目会话、结果 Broker 和结构求解器共 6 组 CTest 通过。本机证据位于 `artifacts/range-fea-roadmap-20261201/m1-1-element-result-identity/`。`contract.json` 保存实施前冻结的三份独立原生读回和容差，`gui-element-real.log`、`gui-element-widget.log` 和 `desktop-regression.junit.xml` 保存验收。此轮验证了 Linux 离屏的读回、视口状态与色标拾取。真实 OpenGL 窗口仍需检查填色、轮廓和不同视角。Agent 指定帧、压电端口和更广的应力坐标／单元矩阵另行复验。
