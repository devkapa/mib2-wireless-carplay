package de.vw.mib.bap.mqbab2.telephone.functions.carplay;

import de.vw.mib.asl.internal.carplay.wcarhmi.WcarTel;
import de.vw.mib.bap.datatypes.BAPEntity;
import de.vw.mib.bap.functions.Array;
import de.vw.mib.bap.functions.ArrayListener;
import de.vw.mib.bap.functions.BAPFunctionListener;
import de.vw.mib.bap.functions.FSGOperationState;
import de.vw.mib.bap.functions.Method;
import de.vw.mib.bap.functions.MethodListener;
import de.vw.mib.bap.functions.Property;
import de.vw.mib.bap.functions.PropertyListener;
import de.vw.mib.bap.mqbab2.common.api.stages.BAPStage;
import de.vw.mib.bap.mqbab2.common.api.stages.BAPStageInitializer;
import de.vw.mib.bap.mqbab2.common.api.stages.Function;
import de.vw.mib.bap.mqbab2.common.arrays.FsgArrayListComplete;
import de.vw.mib.bap.mqbab2.common.arrays.FsgArrayListGenericIdGenerator;
import de.vw.mib.bap.mqbab2.common.arrays.FsgArrayMessageBlockingRequestTracker;
import de.vw.mib.bap.mqbab2.common.arrays.FsgArrayMessageBlockingTracker;
import de.vw.mib.bap.mqbab2.common.arrays.FsgArrayRequestData;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.ActiveUser_Status;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.DialNumber_Result;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.DialNumber_StartResult;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.FSG_OperationState_Status;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.FSG_Setup_Status;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.FavoriteList_ChangedArray;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.FavoriteList_Data;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.FavoriteList_GetArray;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.FavoriteList_StatusArray;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.MissedCallIndication_SetGet;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.MissedCallIndication_Status;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.MobileBatteryLevel_Status;
import de.vw.mib.bap.mqbab2.generated.telephone.serializer.MobileServiceSupport_Status;

/**
 * D-097: the cluster telephone functions (BAP LSG 40) of a wireless CarPlay session, built by TelephoneBindingFactoryCarPlay
 * instead of the stock CarPlay ones only while WcarTel.active(). With the stock values the cluster refuses to dial and
 * only refers to the phone; with a hands-free connection (type 3, telephone state 15) it offers its normal phone screen
 * (values car-verified upstream on another cluster: mib2q-carplay-rgi CARPLAY_TELEPHONY.md).
 */
final class WcarTelStages {
    private WcarTelStages() {
    }

    /** a read-only status property */
    abstract static class Status extends Function implements Property {
        abstract BAPEntity compute();

        public BAPEntity init(BAPStageInitializer i) {
            return this.compute();
        }

        public void process(int n) {
            this.getDelegate().getPropertyListener(this).statusProperty(this.compute(), this);
        }

        public void setFunctionData(BAPStage s, Object o) {
        }

        public void initialize(boolean b) {
        }

        public void uninitialize() {
        }

        public void indicationError(int n, BAPFunctionListener l) {
        }

        public void requestAcknowledge() {
        }

        public void errorAcknowledge() {
        }

        public void getProperty(BAPEntity e, PropertyListener l) {
            l.requestError(128, this);
        }

        public void setGetProperty(BAPEntity e, PropertyListener l) {
            l.requestError(128, this);
        }

        public void ackProperty(BAPEntity e, PropertyListener l) {
            l.requestError(65, this);
        }
    }

    static final class Setup extends Status {
        public int getFunctionId() {
            return 14;
        }

        BAPEntity compute() {
            FSG_Setup_Status s = (FSG_Setup_Status) this.context.dequeueBAPEntity(this, FSG_Setup_Status.class);
            s.mobileConnectionType = FSG_Setup_Status.MOBILE_CONNECTION_TYPE_HANDS_FREE_PROFILE;
            s.phoneCharacteristics.internalSimcardReader = false;
            s.phoneCharacteristics.hfpConnectionToMobilePossible = true;
            s.phoneCharacteristics.rsapConnectionToMobilePossible = false;
            s.phoneCharacteristics.cableConnectionToMobilePossible = false;
            return s;
        }
    }

    static final class OperationState extends Status implements FSGOperationState {
        private boolean systemDependent;
        private int state;

        public int getFunctionId() {
            return 15;
        }

        BAPEntity compute() {
            FSG_OperationState_Status s = (FSG_OperationState_Status) this.context.dequeueBAPEntity(this, FSG_OperationState_Status.class);
            s.op_State = !this.systemDependent ? this.state : this.getValetParkingService().isValetParkingActive() ? 1 : 0;
            s.tel_State = FSG_OperationState_Status.TEL_STATE_MOBILE_ON;
            s.privacyMode.privacyModeActive = false;
            s.privacyMode.enhancedPrivacyModeActive = false;
            return s;
        }

        public void setState(int n) {
            if (this.state != n) {
                this.state = n;
                this.process(-1);
            }
        }

        public int getState() {
            return this.state;
        }

        public void setHMISystemDependent(boolean b) {
            if (this.systemDependent != b) {
                this.systemDependent = b;
                this.process(-1);
            }
        }

        public boolean isSystemDependent() {
            return this.systemDependent;
        }
    }

    static final class Support extends Status {
        public int getFunctionId() {
            return 16;
        }

        BAPEntity compute() {
            MobileServiceSupport_Status s = (MobileServiceSupport_Status) this.context.dequeueBAPEntity(this, MobileServiceSupport_Status.class);
            s.fctList.fctRegisterStateSupported = true;
            s.fctList.fctNetworkProviderSupported = true;
            s.fctList.fctSignalQualitySupported = true;
            s.fctList.fctCallStateSupported = true;
            s.fctList.fctCallInfoSupported = true;
            s.fctList.fctHangupCallSupported = true;
            s.fctList.fctAcceptCallSupported = true;
            s.fctList.fctDialNumberSupported = true;
            s.fctList.fctMissedCallsSupported = true;
            s.fctList.fctReceivedCallsSupported = true;
            s.fctList.fctDialedNumbersSupported = true;
            s.fctList.fctCombinedNumbersSupported = true;
            s.fctList.fctMobileBatteryLevelSupported = true;
            s.fctList.fctMissedCallIndicationSupported = true;
            s.fctList.fctFavoriteListSupported = true;
            return s;                           // everything else stays false (the entity comes reset)
        }
    }

    /** a status that WcarTel wakes when the phone reports a change */
    abstract static class Live extends Status {
        private final Runnable wake = new Runnable() {
            public void run() {
                Live.this.process(-1);
            }
        };

        public BAPEntity init(BAPStageInitializer i) {
            WcarTel.stage(this.getFunctionId(), this.wake, true);
            return this.compute();
        }

        public void uninitialize() {
            WcarTel.stage(this.getFunctionId(), this.wake, false);
        }
    }

    /** D-133: whose phone it is. A Bluetooth phone shows its own name here, stock CarPlay always "Apple CarPlay" */
    static final class User extends Live {
        public int getFunctionId() {
            return 17;
        }

        BAPEntity compute() {
            ActiveUser_Status s = (ActiveUser_Status) this.context.dequeueBAPEntity(this, ActiveUser_Status.class);
            s.userName.setContent(WcarTel.userName());
            return s;
        }
    }

    /** D-100: the phone's battery in the steps of the car's own function */
    static final class Battery extends Live {
        public int getFunctionId() {
            return 43;
        }

        BAPEntity compute() {
            MobileBatteryLevel_Status s = (MobileBatteryLevel_Status) this.context.dequeueBAPEntity(this, MobileBatteryLevel_Status.class);
            s.chargeLevel_Mobile1 = WcarTel.battery();
            s.chargeLevel_Mobile2 = 255;
            s.chargeLevel_Handset1 = 255;
            s.chargeLevel_Handset2 = 255;
            s.warningLevel.mobile1ChargeLevelCritical = WcarTel.batteryLow();
            s.warningLevel.mobile2ChargeLevelCritical = false;
            s.warningLevel.handset1ChargeLevelCritical = false;
            s.warningLevel.handset2ChargeLevelCritical = false;
            return s;
        }
    }

    /** D-100: calls missed during the drive; the cluster clears the notice with 0/0 */
    static final class Missed extends Live {
        public int getFunctionId() {
            return 45;
        }

        BAPEntity compute() {
            MissedCallIndication_Status s = (MissedCallIndication_Status) this.context.dequeueBAPEntity(this, MissedCallIndication_Status.class);
            s.missedCalls = WcarTel.missed();
            s.missedNumbers = 65535;
            return s;
        }

        public void setGetProperty(BAPEntity e, PropertyListener l) {
            MissedCallIndication_SetGet q = (MissedCallIndication_SetGet) e;
            if (q.missedCalls != 0 || q.missedNumbers != 0) {
                l.requestError(65, this);
                return;
            }
            WcarTel.missedSeen();
            l.statusProperty(this.compute(), this);
        }
    }

    /** D-100: the phone's favourites. Not through the car's list 1194: that one holds the driver's own quick-dial buttons */
    static final class Favourites extends Function implements Array {
        private final FsgArrayListComplete list = new FsgArrayListComplete(new FsgArrayListGenericIdGenerator(65535, 1));
        private FsgArrayMessageBlockingTracker tracker;
        private final Runnable wake = new Runnable() {
            public void run() {
                Favourites.this.process(-1);
            }
        };

        public int getFunctionId() {
            return 60;
        }

        private FsgArrayMessageBlockingTracker tracker() {
            if (this.tracker == null) {
                this.tracker = new FsgArrayMessageBlockingRequestTracker(this, this.getDelegate().getArrayListener(this));
            }
            return this.tracker;
        }

        /** "everything may have changed": the cluster then asks for the rows it shows */
        private FavoriteList_ChangedArray changed() {
            FavoriteList_ChangedArray c = (FavoriteList_ChangedArray) this.context.dequeueBAPEntity(this, FavoriteList_ChangedArray.class);
            c.getArrayHeader().setFullRangeUpdate(true);
            return c;
        }

        private void fill() {
            this.list.clear();
            String[][] f = WcarTel.favourites();
            for (int i = 0; i < f.length; i++) {
                FavoriteList_Data d = new FavoriteList_Data(null);
                if (f[i][0].length() == 0) {
                    d.name.setNullString();
                } else {
                    d.name.setContent(f[i][0]);
                }
                d.numberType = 0;
                d.telNumber.setContent(f[i][1]);
                this.list.putElement(i + 1, d, 0L);
            }
        }

        public BAPEntity init(BAPStageInitializer i) {
            this.fill();
            WcarTel.stage(60, this.wake, true);
            return this.changed();
        }

        public void process(int n) {
            this.fill();
            this.tracker().reportChangedArray(this.changed());
        }

        public void getArray(BAPEntity e, ArrayListener l) {
            FavoriteList_GetArray g = (FavoriteList_GetArray) e;
            if (this.tracker().requestGetArray(g)) {
                this.tracker().reportStatusArray(this.page(g));
            }
        }

        FavoriteList_StatusArray page(FavoriteList_GetArray g) {
            int address = g.getArrayHeader().getRecordAddress();
            int max = address == 0 || address == 2 ? 4 : address == 1 ? 5 : address == 15 ? 576 : 0;   // rows that fit one message
            FsgArrayRequestData d = FsgArrayRequestData.computeArrayRequestData(g.getArrayHeader(), this.list, max);
            FavoriteList_StatusArray s = new FavoriteList_StatusArray();
            d.setStatusArrayHeaderDataAndFillRequestData(s, g, this.list);
            d.setTransmissionPosForArbitraryArray(s);
            return s;
        }

        public void setGetArray(BAPEntity e, ArrayListener l) {
            l.requestError(129, this);
        }

        public void setFunctionData(BAPStage s, Object o) {
        }

        public void initialize(boolean b) {
        }

        public void uninitialize() {
            WcarTel.stage(60, this.wake, false);
            this.tracker().reset();
        }

        public void indicationError(int n, BAPFunctionListener l) {
            this.tracker().indicationError(n);
        }

        public void requestAcknowledge() {
            this.tracker().requestAcknowledge();
        }

        public void errorAcknowledge() {
        }
    }

    static final class Dial extends Function implements Method {
        public int getFunctionId() {
            return 26;
        }

        public BAPEntity init(BAPStageInitializer i) {
            return null;
        }

        public void startResult(BAPEntity e, MethodListener l) {
            DialNumber_StartResult r = (DialNumber_StartResult) e;
            boolean none = r.telNumber.isNullString() || r.telNumber.isEmptyString();
            String n = none ? null : r.telNumber.toString();
            int res;
            if (none) {                         // the stock function dials the last number again
                res = WcarTel.redial() ? DialNumber_Result.DIAL_NUMBER_RESULT_SUCCESSFUL : DialNumber_Result.DIAL_NUMBER_RESULT_NOT_SUCCESSFUL;
            } else if (WcarTel.clean(n) == null) {
                res = DialNumber_Result.DIAL_NUMBER_RESULT_NOT_SUCCESSFUL_NUMBER_INVALID;
            } else {
                res = WcarTel.dial(n) ? DialNumber_Result.DIAL_NUMBER_RESULT_SUCCESSFUL : DialNumber_Result.DIAL_NUMBER_RESULT_NOT_SUCCESSFUL;
            }
            this.answer(res, l);
        }

        public void abortResult(BAPEntity e, MethodListener l) {
            this.answer(WcarTel.end() ? DialNumber_Result.DIAL_NUMBER_RESULT_ABORT_SUCCESSFUL
                    : DialNumber_Result.DIAL_NUMBER_RESULT_ABORT_NOT_SUCCESSFUL, l);
        }

        private void answer(int res, MethodListener l) {
            DialNumber_Result r = (DialNumber_Result) this.context.dequeueBAPEntity(this, DialNumber_Result.class);
            r.dialNumber_Result = res;
            l.result(r, this);
        }

        public void process(int n) {
        }

        public void setFunctionData(BAPStage s, Object o) {
        }

        public void initialize(boolean b) {
        }

        public void uninitialize() {
        }

        public void indicationError(int n, BAPFunctionListener l) {
        }

        public void requestAcknowledge() {
        }

        public void errorAcknowledge() {
        }
    }

    /** the stock stage keeps its call bookkeeping and its answer to the cluster; its own key to a wired phone reaches nobody here */
    static final class Accept extends AcceptCallCarPlay {
        public void startResult(BAPEntity e, MethodListener l) {
            WcarTel.accept();
            super.startResult(e, l);
        }
    }

    static final class Hangup extends HangupCallCarPlay {
        public void startResult(BAPEntity e, MethodListener l) {
            WcarTel.end();
            super.startResult(e, l);
        }
    }
}
