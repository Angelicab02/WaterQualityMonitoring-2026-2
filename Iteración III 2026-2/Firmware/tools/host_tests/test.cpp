#include <cassert>
#include "CyclePolicy.h"
#include "RTCMemory.h"
int main() {
    using namespace CyclePolicy;
    assert(std::abs(batteryVolts(2084)-8.4)<0.01);
    assert(sleepSeconds(3600, 1501)==3598);
    assert(sleepSeconds(3600, 3600000)==1);
    uint8_t val=0, good[]={0x18,0x05,0x00,255,0x0D};
    assert(decodeTurbidity(good,val) && val==255);
    good[0]=0; assert(!decodeTurbidity(good,val));
    good[0]=0x18; good[4]=0; assert(!decodeTurbidity(good,val));
    RTCMemoryManager rtc(false);
    rtc.initialize();
    assert(rtc.validateIntegrity());
    auto reading=rtc.createFullReading(25,7,128,100,200,0);
    assert(reading.valid && reading.turbidity_raw==128 && isnan(reading.turbidity));
    for(int i=0;i<160;i++) {
        reading=rtc.createFullReading(25,7,128,100,200,0);
        assert(rtc.storeReading(reading));
    }
    assert(rtc.validateIntegrity());
    assert(rtc.getPendingCount()==160);
    assert(!rtc.storeReading(rtc.createFullReading(25,7,128,100,200,0)));
    RTCMemoryManager::SensorReading pending{};
    assert(rtc.getOldestPending(pending) && pending.reading_number==1);
    assert(!rtc.confirmPending(2));
    assert(rtc.confirmPending(1));
    assert(rtc.getPendingCount()==159 && rtc.validateIntegrity());
    assert(rtc.storeReading(rtc.createFullReading(25,7,128,100,200,0)));
    for(uint32_t i=2;i<=161;i++) {
        assert(rtc.getOldestPending(pending) && pending.reading_number==i);
        assert(rtc.confirmPending(i));
    }
    assert(rtc.getPendingCount()==0 && rtc.validateIntegrity());
    printf("PASS: battery ratio, sleep timing, UART frame, FIFO full/ACK/wrap, CRC. RTC struct=%zu bytes\n",sizeof(RTCMemoryManager::RTCDataStructure));
}
