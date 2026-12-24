package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * Stage H v2 (ported from the 2026-10-13 prototype, logic unchanged): every HMI action the feedback policy may take. Each one is a stock
 * HMI system event of the SMI ASL device (ASLSmartPhoneIntegrationSystemEventConstants), fired the way SMI fires
 * it; the only ASL properties ever written are 2910020 (requested device name) and 2910019 (requested method = 2),
 * both inside showConnecting (inherited from HmiSink).
 * NEVER (enforced by the host test): property 2910016/2910021-2910024, observers, DSI, events
 * 2910001/2910003/2910005/2910008-2910011/2910017/2910018/2910019/2910021-2910032. Properties 2910017/2910018 only
 * through setActiveCarPlay (D-074, behind the wcarhmi.cptile marker).
 */
public interface FeedbackSink extends HmiSink {
    /** HMI event 2910007: PO_SMI_INFO_CONNECTION_FAILED (Psicf, i18n 5452, no arguments). Also leaves Psisc. */
    void showFailed();

    /** HMI event 2910006: PO_SMI_INFO_DISCONNECT (Psid, i18n 5453, ${0} = HMI 45776 set by the last 2910004 copy). */
    void showDisconnected();

    /** HMI event 2910012 (canvas option only): SMI context request (sub 43 IT#0 -> broadcast 1234002011). */
    void requestSmiContext();

    /** HMI event 2910002 (canvas option only): sub 43 state 16 TT#3 -> CarPlay bridge (state 28, view Cm_0409). */
    void enterCanvas();

    /** HMI event 2910013 (canvas option only): sub 43 IT#5, guard 37864 (bridge active) -> 1234003687 leave. */
    void leaveCanvas();

    /**
     * D-075: the phone's OEM app tile (requestUI) while 2910018 = 2: ASL observer 6100007
     * ASL_SMARTPHONEINTEGRATION_LEFT_CARPLAY_WITH_OEM_BUTTON, exactly what stock carplay DSIHandler
     * .handledsiCarPlayOemAppSelected fires for wired CarPlay (the HMI then shows the main menu).
     */
    void leaveToMenu();

    /**
     * Stage H2 (2026-10-14, canvas option only): ASL LIST 2910008 (CarPlay canvas dimension; not the HMI event
     * of the same number) := the skin's Layout.Carplay.Canvas_Dimension (1264x640 on K4525), exactly the list
     * update stock ASLHandler.sendStartService makes, minus DSI startService. Only consumer: the Cm_0409 canvas
     * size. In memory only; no audio, persistence, BAP or DSI. research/notes/2026-10-14_WCAR_ONSCREEN_HMI_TRACE.md §4.
     */
    void setCanvasSize();

    /**
     * Stage H2: publish the canvas geometry the stock phone would get (skin canvas size, offset, and the
     * physical millimetres computed like sendStartService) to /dev/shmem/wcar_hmi.txt for wcard_v2's /info and
     * decoder window. Read-only on the HMI side.
     */
    void publishGeometry();

    /**
     * D-074 (wcarhmi.cptile): stock's "CarPlay is the active smartphone connection" for our wireless session.
     * on: ASL 2910018 (current active connection method) := 2 CarPlay and, when row >= 0, 2910017 (its App-Connect
     * list row) := row - the main-menu App-Connect tile then reads "Apple CarPlay" and goes straight back into the
     * CarPlay screen, and a tap on that row skips the "Please note" (Pscedt) popup (SMI choice state 34 / 1193-1196).
     * off: 2910017 := -1, then 2910018 := 0 (stock DSIHandler 364-369 order). The gate is re-checked on the ASL thread:
     * while the stock (wired) flow owns SMI nothing is written.
     */
    void setActiveCarPlay(boolean on, int row);
}
