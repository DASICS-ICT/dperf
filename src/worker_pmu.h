/* Two successive pinned groups, on the packet worker, with exact packet deltas. */
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <inttypes.h>
#include <time.h>

static __thread int wp_fd[7], wp_state, wp_group;
static __thread uint64_t wp_rx, wp_tx, wp_begin;
static const char *wp_group_names[] = {"stalls", "cache"};
static const char *wp_names[2][7] = {
    {"cycles","instructions","load_stall","store_stall","icache_stall","agu_stall","l2d_refill"},
    {"cycles","instructions","l1i_refill","l1d_refill","l2d_refill","loads","stores"}
};
static const uint64_t wp_raw[2][7] = {
    {0,0,0xe7,0xe8,0xe1,0xe5,0x17}, {0,0,0x01,0x03,0x17,0x06,0x07}
};
static uint64_t wp_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000ULL+t.tv_nsec;
}
static void wp_check(int r,const char *op) { if(r<0){perror(op);exit(1);} }
static void wp_open(void) {
    for(int i=0;i<7;i++) {
        struct perf_event_attr a={0};
        a.size=sizeof(a); a.type=i<2?PERF_TYPE_HARDWARE:7;
        a.config=i==0?PERF_COUNT_HW_CPU_CYCLES:i==1?PERF_COUNT_HW_INSTRUCTIONS:wp_raw[wp_group][i];
        a.disabled=i==0; a.pinned=i==0; a.exclude_kernel=1; a.exclude_hv=1;
        a.read_format=PERF_FORMAT_GROUP|PERF_FORMAT_TOTAL_TIME_ENABLED|PERF_FORMAT_TOTAL_TIME_RUNNING;
        wp_fd[i]=syscall(__NR_perf_event_open,&a,0,-1,i==0?-1:wp_fd[0],0);
        wp_check(wp_fd[i],"worker perf_event_open");
    }
}
static void wp_start(void) {
    wp_check(ioctl(wp_fd[0],PERF_EVENT_IOC_RESET,PERF_IOC_FLAG_GROUP),"reset PMU");
    wp_rx=g_net_stats.pkt_rx; wp_tx=g_net_stats.pkt_tx; wp_begin=wp_ns();
    wp_check(ioctl(wp_fd[0],PERF_EVENT_IOC_ENABLE,PERF_IOC_FLAG_GROUP),"enable PMU");
}
static void wp_stop(void) {
    wp_check(ioctl(wp_fd[0],PERF_EVENT_IOC_DISABLE,PERF_IOC_FLAG_GROUP),"disable PMU");
    uint64_t end=wp_ns(),rx=g_net_stats.pkt_rx-wp_rx,tx=g_net_stats.pkt_tx-wp_tx;
    struct {uint64_t nr,enabled,running,value[7];} v;
    ssize_t got=read(wp_fd[0],&v,sizeof(v));
    if(got!=sizeof(v)||v.nr!=7||v.running==0||v.running!=v.enabled) {
        fprintf(stderr,"PMU group unavailable/multiplexed: read=%zd\n",got); exit(1);
    }
    flockfile(stdout);
    printf("WORKER_PMU {\"group\":\"%s\",\"rx_packets\":%"PRIu64",\"tx_packets\":%"PRIu64
        ",\"elapsed_ns\":%"PRIu64",\"enabled_ns\":%"PRIu64",\"running_ns\":%"PRIu64,
        wp_group_names[wp_group],rx,tx,end-wp_begin,v.enabled,v.running);
    for(int i=0;i<7;i++) printf(",\"%s\":%"PRIu64,wp_names[wp_group][i],v.value[i]);
    printf(",\"lcore\":%u,\"cpu\":%d,\"begin_ns\":%"PRIu64",\"end_ns\":%"PRIu64"}\n",rte_lcore_id(),rte_lcore_to_cpu_id(rte_lcore_id()),wp_begin,end); fflush(stdout); funlockfile(stdout);
    for(int i=0;i<7;i++) close(wp_fd[i]);
}
static void worker_pmu_tick(struct work_space *ws) {
    uint64_t sec=ws->time.second.count;
    if(wp_state==0){wp_open();wp_state=1;}
    if(wp_state==1&&sec>=17){wp_start();wp_state=2;}
    else if(wp_state==2&&sec>=23){wp_stop();wp_group=1;wp_open();wp_start();wp_state=3;}
    else if(wp_state==3&&sec>=29){wp_stop();wp_state=4;}
}
