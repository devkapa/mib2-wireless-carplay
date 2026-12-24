package de.vw.mib.asl.internal.carplay.wcarhmi;

/** Stage H: the only two HMI actions stage H may take (display-only SMI "connecting" popup). */
public interface HmiSink {
    /** 2910020 := label, 2910019 := 2 (Apple CarPlay), then HMI system event 2910004 (opens PO_SMI_INFO_START_CONNECTION). */
    void showConnecting(String label);

    /** HMI system event 2910020 (only consumer: deactivation trigger of dynamic statemachine 499 = Psisc). */
    void closeConnecting();
}
