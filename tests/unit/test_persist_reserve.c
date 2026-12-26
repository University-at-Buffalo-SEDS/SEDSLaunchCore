/* launchcore_persist_space_strict / launchcore_persist_reserve_strict: free
 * space, compaction on demand, power cuts at every program/erase step of the
 * reserve's compaction. Reuses the physical granule/1->0 fault driver. */
#define PERSIST_REPAIR_NO_MAIN
#include "test_persist_strict_repair.c"

#define FLAG UINT32_C(0x464C5354) /* a 1-byte state written many times, like a flight state */
/* The test store is small (two 512-byte banks): 6 one-byte records of budget. */
#define WRITES 6u

static launchcore_persist_space_t space_of(void)
{
    launchcore_persist_space_t space;launchcore_persist_strict_info_t info;
    unsigned w=writes,e=erases;
    assert(launchcore_persist_space_strict(&space,&info)==LAUNCHCORE_PERSIST_OK);
    assert(info.health==LAUNCHCORE_PERSIST_HEALTH_HEALTHY);
    assert(writes==w&&erases==e); /* read-only */
    return space;
}

/* Writes the 1-byte state until fewer than `left` bytes are free. */
static void fill_until(uint32_t left)
{
    launchcore_persist_strict_info_t info;uint8_t v=0;
    while(space_of().free>=left+LAUNCHCORE_PERSIST_RECORD_SPAN(1,granule)) {
        v^=1u;assert(launchcore_persist_set_strict(FLAG,&v,1,&info)==LAUNCHCORE_PERSIST_OK);
    }
    counters();
}

/* n writes of the 1-byte state; returns the erases they did. */
static unsigned flight_writes(unsigned n)
{
    launchcore_persist_strict_info_t info;unsigned e=erases;
    for(unsigned i=0;i<n;++i){uint8_t v=(uint8_t)(i&1u);assert(launchcore_persist_set_strict(FLAG,&v,1,&info)==LAUNCHCORE_PERSIST_OK);}
    return erases-e;
}

static void space_and_span(unsigned width)
{
    seed_store(width,true);
    assert(LAUNCHCORE_PERSIST_RECORD_SPAN(1,width)==aligned(24u+1u));
    assert(LAUNCHCORE_PERSIST_RECORD_SPAN(68,width)==aligned(24u+68u));
    launchcore_persist_space_t before=space_of();
    assert(before.bank_size==geometry.persistent_data_size/2u);
    assert(before.free==before.bank_size-before.used&&before.live<=before.used);
    launchcore_persist_strict_info_t info;uint8_t v=1;
    assert(launchcore_persist_set_strict(FLAG,&v,1,&info)==LAUNCHCORE_PERSIST_OK);
    launchcore_persist_space_t after=space_of();
    assert(after.used==before.used+LAUNCHCORE_PERSIST_RECORD_SPAN(1,width));
    assert(after.live==before.live+LAUNCHCORE_PERSIST_RECORD_SPAN(1,width));
    v=0;assert(launchcore_persist_set_strict(FLAG,&v,1,&info)==LAUNCHCORE_PERSIST_OK);
    launchcore_persist_space_t again=space_of();
    assert(again.used==after.used+LAUNCHCORE_PERSIST_RECORD_SPAN(1,width)&&again.live==after.live); /* superseded */
    assert(again.free_after==again.bank_size-again.live);
    /* VIRGIN and bad arguments: nothing written. */
    small_reset(width);launchcore_persist_space_t s;
    assert(launchcore_persist_space_strict(&s,&info)==LAUNCHCORE_PERSIST_NOT_FOUND&&info.health==LAUNCHCORE_PERSIST_HEALTH_VIRGIN);
    bool compacted=true;
    assert(launchcore_persist_reserve_strict(64,&compacted,&info)==LAUNCHCORE_PERSIST_NOT_FOUND&&!compacted);
    assert(writes==0&&erases==0);
    assert(launchcore_persist_space_strict(NULL,&info)==LAUNCHCORE_PERSIST_INVALID_ARGUMENT);
    assert(launchcore_persist_space_strict(&s,NULL)==LAUNCHCORE_PERSIST_INVALID_ARGUMENT);
    assert(launchcore_persist_reserve_strict(64,NULL,NULL)==LAUNCHCORE_PERSIST_INVALID_ARGUMENT);
    printf("reserve granule%u space query matches the appends, read-only: PASS\n",width);
}

static void reserve_behaviour(unsigned width)
{
    const uint32_t budget=WRITES*LAUNCHCORE_PERSIST_RECORD_SPAN(1,width);
    launchcore_persist_strict_info_t info;bool compacted;
    /* Without a reserve, the same writes on a nearly full bank compact. */
    seed_store(width,true);fill_until(budget/2u);
    assert(flight_writes(WRITES)>0u);
    /* Enough free: nothing written. */
    seed_store(width,true);compacted=true;
    assert(launchcore_persist_reserve_strict(budget,&compacted,&info)==LAUNCHCORE_PERSIST_OK&&!compacted);
    assert(writes==0&&erases==0);
    /* Nearly full: the reserve compacts once; the writes then never erase. */
    seed_store(width,true);
    uint8_t dead[40];memset(dead,7,sizeof dead);
    assert(launchcore_persist_set_strict(0x44454144u,dead,sizeof dead,&info)==LAUNCHCORE_PERSIST_OK);
    assert(launchcore_persist_delete_strict(0x44454144u,&info)==LAUNCHCORE_PERSIST_OK);
    fill_until(budget/2u);
    const uint32_t generation=(assert(launchcore_persist_probe_strict(&info)==LAUNCHCORE_PERSIST_OK),info.bank_generation);
    const uint32_t sequence=info.max_sequence;
    assert(launchcore_persist_reserve_strict(budget,&compacted,&info)==LAUNCHCORE_PERSIST_OK&&compacted);
    assert(erases==1u&&info.bank_generation==generation+1u&&info.max_sequence==sequence);
    assert(space_of().free>=budget);
    require_intact(STRICT_APPEND,LAUNCHCORE_PERSIST_CORRUPT); /* KEY (1), CAL, PEND byte-exact */
    size_t n=sizeof dead;assert(launchcore_persist_get_strict(0x44454144u,dead,&n,&info)==LAUNCHCORE_PERSIST_NOT_FOUND);
    assert(info.record==LAUNCHCORE_PERSIST_RECORD_DELETED); /* tombstone kept */
    counters();assert(flight_writes(WRITES)==0u);
    uint8_t got=9;n=1;assert(launchcore_persist_get_strict(FLAG,&got,&n,&info)==LAUNCHCORE_PERSIST_OK&&got==1u);
    /* A second reserve right away: enough free now, nothing written. */
    seed_store(width,true);fill_until(budget/2u);
    assert(launchcore_persist_reserve_strict(budget,&compacted,&info)==LAUNCHCORE_PERSIST_OK&&compacted);
    counters();assert(launchcore_persist_reserve_strict(budget,&compacted,&info)==LAUNCHCORE_PERSIST_OK&&!compacted);
    assert(writes==0&&erases==0);
    /* More than a compacted bank can give: NO_SPACE, nothing written. */
    seed_store(width,true);fill_until(budget/2u);
    const launchcore_persist_space_t s=space_of();
    assert(launchcore_persist_reserve_strict(s.free_after+1u,&compacted,&info)==LAUNCHCORE_PERSIST_NO_SPACE&&!compacted);
    assert(writes==0&&erases==0);
    printf("reserve granule%u compacts once when low, then the writes erase nothing (without it they erase): PASS\n",width);
}

static launchcore_persist_status_t reserve_op(unsigned kind)
{
    (void)kind;launchcore_persist_strict_info_t info;
    return launchcore_persist_reserve_strict(WRITES*LAUNCHCORE_PERSIST_RECORD_SPAN(1,granule),NULL,&info);
}
static void prepare_reserve(unsigned width)
{
    seed_store(width,true);fill_until(3u*LAUNCHCORE_PERSIST_RECORD_SPAN(1,width));
}

/* A power cut at every program and erase step of the reserve, then the boot
 * repair (and a cut inside that repair): a healthy store with every committed
 * record, and a reserve that then succeeds. */
static void reserve_interrupted(unsigned width)
{
    prepare_reserve(width);events=0;assert(reserve_op(0)==LAUNCHCORE_PERSIST_OK);const unsigned total=events;
    unsigned corrupt=0,nested=0;
    for(unsigned p=0;p<=total;++p) {
        prepare_reserve(width);cut_after=p;
        launchcore_persist_status_t op=reserve_op(0);cut_after=UINT32_MAX;counters();
        launchcore_persist_strict_info_t info;bool was_corrupt=launchcore_persist_probe_strict(&info)!=LAUNCHCORE_PERSIST_OK;
        if(p<total)assert(op!=LAUNCHCORE_PERSIST_OK);
        if(was_corrupt)++corrupt;
        stage();bool changed=false;
        assert(repair(&changed)==LAUNCHCORE_PERSIST_OK&&changed==was_corrupt);
        require_intact(STRICT_APPEND,LAUNCHCORE_PERSIST_CORRUPT);require_idempotent();
        uint8_t got=9;size_t n=1;assert(launchcore_persist_get_strict(FLAG,&got,&n,&info)==LAUNCHCORE_PERSIST_OK);
        counters();assert(reserve_op(0)==LAUNCHCORE_PERSIST_OK);
        require_intact(STRICT_APPEND,LAUNCHCORE_PERSIST_CORRUPT);
        uint8_t after=9;n=1;assert(launchcore_persist_get_strict(FLAG,&after,&n,&info)==LAUNCHCORE_PERSIST_OK&&after==got);
        counters();assert(flight_writes(WRITES)==0u);
        if(!was_corrupt)continue;
        unstage();events=0;assert(repair(&changed)==LAUNCHCORE_PERSIST_OK);const unsigned repair_events=events;
        for(unsigned q=0;q<repair_events;++q) {
            unstage();cut_after=q;(void)repair(&changed);cut_after=UINT32_MAX;counters();
            assert(repair(&changed)==LAUNCHCORE_PERSIST_OK);require_intact(STRICT_APPEND,LAUNCHCORE_PERSIST_CORRUPT);
            require_idempotent();++nested;
        }
    }
    assert(corrupt>0);
    printf("reserve granule%u: %u cuts (%u left corrupt) repaired, %u cuts inside repair; reserve then succeeds: PASS\n",
        width,total+1u,corrupt,nested);
}

int main(void) {
    assert(launchcore_storage_init()==LAUNCHCORE_STORAGE_OK);backing=launchcore_storage_driver();
    for(unsigned width=8;width<=16;width+=8) {
        space_and_span(width);
        reserve_behaviour(width);
        reserve_interrupted(width);
    }
    puts("persist reserve: PASS");return 0;
}
