package com.example.rk3288_opencv.assistant.feed;

/**
 * 通用信息流卡片信封（A3-3，与设计规格 §7.2 / C++ FeedCardEnvelope 字段对齐）。
 */
public final class AssistantFeedCard {
    public String cardId = "";
    public String cardType = "";
    public String source = "";
    public String visibility = "";  // public_lockscreen | private_unlocked
    public int priority = 50;
    public long docRev = 0L;
    public long issuedUtcMs = 0L;
    public int ttlSec = 0;
    public String title = "";
    public String summary = "";
    public String payloadJson = "{}";

    public AssistantFeedCard copy() {
        AssistantFeedCard c = new AssistantFeedCard();
        c.cardId = cardId;
        c.cardType = cardType;
        c.source = source;
        c.visibility = visibility;
        c.priority = priority;
        c.docRev = docRev;
        c.issuedUtcMs = issuedUtcMs;
        c.ttlSec = ttlSec;
        c.title = title;
        c.summary = summary;
        c.payloadJson = payloadJson;
        return c;
    }
}
