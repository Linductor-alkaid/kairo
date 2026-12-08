# kairo 文档索引

`docs/` 分三层，更新规则不同：

- **当前规范**：描述现行行为，随代码同步修改，受 `scripts/check_docs_drift.sh` 检查（旧命名、已删除 API、失效的相对链接不得出现）。
- **设计记录**：记录决策与语义的来由。仍在演进的文档持续维护；已交付的保留为设计快照，文首状态行写明交付版本。
- **历史归档**（`archive/`）：只读，不做漂移检查。

当前版本见仓库根目录的 `README.md`，逐版本的变更见 [CHANGELOG](../CHANGELOG.md)。

## 当前规范

| 文档 | 内容 |
| --- | --- |
| [API.md](API.md) | 公开 API、配置与类型的契约说明 |
| [MIGRATION.md](MIGRATION.md) | 版本升级与迁移指南 |
| [BUILD.md](BUILD.md) | 构建选项、静态/动态库、安装与 `find_package` 集成 |
| [COVERAGE.md](COVERAGE.md) | gcov + lcov 覆盖率的生成方法 |
| [RELEASE_CHECKLIST.md](RELEASE_CHECKLIST.md) | 发版前的文档同步清单 |
| [packaging/](packaging/) | Linux、Windows、deb 与 Android 的打包指南 |
| [setup/opencl_setup.md](setup/opencl_setup.md) | OpenCL 测试环境搭建 |
| [design/external_event_loop_interop.md](design/external_event_loop_interop.md) | 与 asio strand 等外部事件循环协作的指南 |

## 设计记录

| 文档 | 状态 |
| --- | --- |
| [design/scheduling_runtime.md](design/scheduling_runtime.md) | **持续维护**。0.6.0–0.7.3 的调度运行时：路由管线、反馈聚合、自适应调度、能力缓存、deadline policy、资源预留、TaskResult；§18 是接口冻结清单与 0.8 预留方向 |
| [design/roadmap_v0.7.md](design/roadmap_v0.7.md) | 0.7 系列路线图。已发布至 v0.7.4；§5.2 稳定化余项与 §6 未完成 |
| [design/allocation_optimization_proposal.md](design/allocation_optimization_proposal.md) | 堆分配优化方案。阶段一（v0.7.2）、阶段二（v0.7.3）已落地，实施记录在 §9/§10；阶段三未启动 |
| [design/bounded_admission.md](design/bounded_admission.md) | 总量有界 admission。已随 v0.5.0 交付 |
| [design/serial_execution_context.md](design/serial_execution_context.md) | `SerialExecutionContext` 与 `submit_on`。已随 v0.5.0 交付 |
| [design/subject_bucket_admission.md](design/subject_bucket_admission.md) | 分主体在途份额 admission。已随 v0.7.3 交付 |
| [design/dependency_driven_scheduling.md](design/dependency_driven_scheduling.md) | 依赖驱动调度。已随 v0.5.2 交付 |
| [design/priority_refactoring_decision.md](design/priority_refactoring_decision.md) | 优先级语义并入调度器的决策。已随 v0.7.2 交付 |
| [design/safety_net_design.md](design/safety_net_design.md) | 懒初始化与退出时自动关闭两项兜底策略 |
| [design/android_port.md](design/android_port.md) | Android 适配。一期已交付；真机 smoke 与 big.LITTLE 验证未完成 |
| [design/submit_auto_enhancement_proposal.md](design/submit_auto_enhancement_proposal.md) | 0.7.1 `submit_auto` 增强的规划期草案，已随 v0.7.1 落地；落地形态有偏差，以路线图 §3 为准 |
| [design/task_cancellation_and_timers.md](design/task_cancellation_and_timers.md) | 设计快照。协作取消与定时句柄已随 v0.5.0 交付 |
| [design/lifecycle_monitor_design.md](design/lifecycle_monitor_design.md) | 设计快照。生命周期快照能力已随 v0.3.1 交付 |
| [design/executor.md](design/executor.md) | 设计快照。0.1 时代的架构总纲 |
| [design/comm_facade.md](design/comm_facade.md) | 设计快照。0.4.0 的通信 facade 设计 |
| [design/unified_facade_and_auto_routing.md](design/unified_facade_and_auto_routing.md) | 设计快照。0.3.1 的统一 facade 与意图路由 |
| [design/blocking_io_executor.md](design/blocking_io_executor.md) | 设计快照。Blocking I/O worker 设计 |
| [design/gpu_executor.md](design/gpu_executor.md) | 设计快照。GPU 执行器设计 |
| [design/lockfree_user_api.md](design/lockfree_user_api.md) | 设计快照。`LockFreeTaskExecutor` 用户接口设计 |
| [CODE_REVIEW_2026-09-30.md](CODE_REVIEW_2026-09-30.md) | 历史记录。2026-09-30 的一次性代码审查及其后各阶段的修复执行记录（至 2026-10-19） |

## 性能与优化记录

| 目录 | 内容 |
| --- | --- |
| [performance/](performance/) | 基准数据与结果报告：0.7.0 清债、反馈聚合、自适应调度、lockfree 系列、Android A3 验证、批量提交基线 |
| [optimization/](optimization/) | v0.1.x–v0.2.x 时期（2026-01 至 2026-03）的优化记录，只作历史数据保留 |

## 面向 AI 代理

| 目录 | 内容 |
| --- | --- |
| [skill/kairo-integration/](skill/kairo-integration/) | 应用集成技能：按请求路由到对应的参考卡 |
| [skill/kairo-maintainer/](skill/kairo-maintainer/) | 维护者知识地图：能力卡、实现路径与测试族索引 |

## 历史归档

`archive/` 下的内容只读：

- `archive/todolists/`：各阶段的计划文档，含[性能审查收敛计划](archive/todolists/performance_audit_2026-09_plan.md)（PA-1~36 台账，文首有状态复核）。
- `archive/optimization/`：基于 v0.2.0 的早期优化路线图与优化记录。
- `archive/superpowers/`：object pool ABA 修复的设计与计划（2026-04）。
- `archive/cpp-project-design.md`：项目最初的 C++ 实现设计方案。
- `archive/user_guide_website.md`：用户手册网站的首版规划。

归档文档的内部链接不做检查，路径可能已随文件搬移而失效。

## 其他

- [kairo.png](kairo.png)：README 使用的 Logo。
- `character/`：吉祥物立绘源图，没有被其他文档引用。
- `website/`（位于仓库根目录）：面向用户的 VitePress 站点，中英文分列于 `zh/` 与 `en/`，构建与检查命令见 [website/README.md](../website/README.md)。

## 修改文档时

1. 行为变更要同步修改对应的当前规范文档和设计记录。
2. 新增或搬移文档后更新本索引，并运行 `scripts/check_docs_drift.sh` 与 `npm run docs:check --prefix website`。
