package de.vw.mib.asl.internal.carplay.wcarhmi;

import org.dsi.ifc.bluetooth.DSIBluetoothListener;
import org.dsi.ifc.bluetooth.DiscoveredDevice;
import org.dsi.ifc.bluetooth.MasterRoleRequestStruct;
import org.dsi.ifc.bluetooth.PasskeyStateStruct;
import org.dsi.ifc.bluetooth.ReconnectInfo;
import org.dsi.ifc.bluetooth.RequestIncomingService;
import org.dsi.ifc.bluetooth.ServiceRequestStateStruct;
import org.dsi.ifc.bluetooth.TrustedDevice;

/**
 * D-081: the outcome of stage H's DSIBluetooth requests (BtDsi). Registered as a response listener on the SMI target
 * that BtDsi's proxy uses, so the ASL proxy delivers the responses to our own requests (and their timeouts as
 * asyncException) here instead of dropping them ("No response listener registered"). Log only; it never calls back.
 * The trial-30..33 drops were sent blind: whether the car's Bluetooth app refused them (result codes, e.g. 17
 * NOT_APPLICABLE, 22 CARPLAY_ACTIVE) or never answered (a timeout) is what this shows.
 */
final class BtDsiListener implements DSIBluetoothListener {

    private static void say(String s) {
        AslHmiSink.Log l = BtDsi.listenerLog;
        if (l != null) {
            l.log(s);
        } else {
            WcarHmiBridge.log(s);
        }
    }

    static String result(int r) {
        switch (r) {
            case 0: return "OK";
            case 1: return "INTERMEDIATE";
            case 2: return "ABORTED";
            case 3: return "ERROR_GENERAL";
            case 7: return "SERVICE_NOT_SUPPORTED";
            case 8: return "PAGE_TIMEOUT";
            case 9: return "INSTANCE_NOT_EXIST";
            case 11: return "DEVICE_NOT_TRUSTED";
            case 17: return "NOT_APPLICABLE";
            case 18: return "SERVICE_REJECTED";
            case 19: return "SERVICE_CONNECT_TIMEOUT";
            case 22: return "CARPLAY_ACTIVE";
            case 23: return "ANDROID_AUTO_ACTIVE";
            default: return "result " + r;
        }
    }

    public void responseDisconnectService(String addr, int service, int res) {
        say("btspi: responseDisconnectService(" + WcarHmiBridge.red(addr) + ", 0x" + Integer.toHexString(service) + ") -> " + result(res));
    }

    public void responseConnectService(String addr, String name, int service, int instance, int res) {
        say("bt-connect: responseConnectService(" + WcarHmiBridge.red(addr) + ", 0x" + Integer.toHexString(service) + ") -> " + result(res));
    }

    public void deviceDisonnectionInfo(String addr, String name, int info) {
        say("btspi: deviceDisconnectionInfo(" + WcarHmiBridge.red(addr) + ") info " + info);
    }

    public void asyncException(int code, String msg, int reqType) {
        say("btspi: DSIBluetooth asyncException code " + code + " request " + reqType + " (" + (msg == null ? "-" : msg) + ")"
                + (reqType == 1004 ? " - our disconnect timed out or failed" : reqType == 1001 ? " - our connect timed out or failed" : ""));
    }

    // ---- the rest of DSIBluetoothListener: not asked for, ignored
    public void responseAbortConnectService(int r) {
    }

    public void responseAbortInquiry(int r) {
    }

    public void responseAcceptIncomingServiceRequest(int r) {
    }

    public void responseConnectServiceToInstance(String a, String n, int s, int i, int r) {
    }

    public void responseGetServices(String a, String n, int s, int r) {
    }

    public void responseInquiry(int a, int r) {
    }

    public void responsePasskeyResponse(String a, String n, int r) {
    }

    public void responseRemoveAuthentication(String a, String n, int r) {
    }

    public void responseRestoreFactorySettings(int r) {
    }

    public void responseSetA2DPUserSetting(int r) {
    }

    public void responseSetAccessibleMode(int r) {
    }

    public void responseSwitchBTState(int r) {
    }

    public void removeAuthenticationNoSupport(String a, String n) {
    }

    public void updateAccessibleMode(int m, boolean b, int v) {
    }

    public void updateBTState(int s, int v) {
    }

    public void updateDiscoveredDevices(DiscoveredDevice d, int v) {
    }

    public void updateHUCandBTHSState(int s, int v) {
    }

    public void updateIncomingServiceRequest(RequestIncomingService r, int v) {
    }

    public void updateMasterRoleRequestError(MasterRoleRequestStruct m, int v) {
    }

    public void updatePasskeyState(PasskeyStateStruct p, int v) {
    }

    /** D-085 bt-watch: change-only, names redacted */
    private static String lastReco, lastReq, lastPrio;

    static String reconnectText(int indicator, String[] names, int[] services) {
        StringBuffer b = new StringBuffer("reconnectIndicator " + indicator);
        int n = names == null ? 0 : names.length;
        b.append(" (").append(n).append(" device(s)");
        for (int i = 0; i < n; i++) {
            b.append(i == 0 ? ": " : ", ").append(WcarHmiBridge.red(names[i]));
            if (services != null && i < services.length) {
                b.append(" 0x").append(Integer.toHexString(services[i]));
            }
        }
        return b.append(")").toString();
    }

    public void updateReconnectIndicator(ReconnectInfo r, int v) {
        if (r == null) {
            return;
        }
        String t = reconnectText(r.reconnectIndicator, r.deviceNameList, r.serviceTypeList) + " valid " + v;
        if (!t.equals(lastReco)) {
            lastReco = t;
            say("bt-watch: " + t);
        }
    }

    public void updateServiceRequestState(ServiceRequestStateStruct s, int v) {
        if (s == null) {
            return;
        }
        String t = "serviceRequestState " + s.btServiceRequestState + " " + WcarHmiBridge.red(s.btDeviceAddress) + " valid " + v;
        if (!t.equals(lastReq)) {
            lastReq = t;
            say("bt-watch: " + t);
        }
    }

    public void updateSupportedBTProfiles(int p, int v) {
    }

    public void updateTrustedDevices(TrustedDevice[] d, int v) {
    }

    public void updateUserFriendlyName(String n, int v) {
    }

    public void updateA2DPUserSetting(boolean b, int v) {
    }

    public void updatePriorizedDeviceReconnect(boolean b, String a, int v) {
        String t = "priorizedDeviceReconnect " + b + " " + WcarHmiBridge.red(a) + " valid " + v;
        if (!t.equals(lastPrio)) {
            lastPrio = t;
            say("bt-watch: " + t);
        }
    }

    public void serviceRejectNoSupport(String a, String n) {
    }

    public void responseReconnectSuspend(int r) {
    }

    public void responseSetPriorizedDeviceReconnect(int r) {
    }
}
