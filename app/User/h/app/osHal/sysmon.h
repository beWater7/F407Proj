#ifndef __SYSMON_H__
#define __SYSMON_H__

/* 启动 CPU/内存阈值监控任务（低优先级，5s 采样）。 */
void sysmon_start(void);

#endif /* __SYSMON_H__ */
