package de.vw.mib.asl.internal.carplay.wcarhmi;

/** Stage H: true only while no stock (wired) smartphone-integration activity exists; any doubt = false. */
public interface Gate {
    boolean wiredIdle();
}
