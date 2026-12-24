package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * Supplier for the BT-connected phone's display name, used when the wireless daemon has
 * not learned the peer name yet (wcard_v2 only sees it at SETUP, after CONNECTING began).
 * Implementations must be safe to call from the poller thread (they return a cached value;
 * the actual datapool read happens on the ASL thread - see BtPhoneName).
 */
public interface PeerNameSource {
    /** "" when no BT phone name is known; never null. */
    String bluetoothPhoneName();
}
