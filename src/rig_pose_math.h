#pragma once
#include <cmath>

// Tracking coordinates: +Y up, -Z forward, +X right.
// Recline is local X pitch; turning over is local Y (the spine), which
// becomes horizontal after recline. All angles are radians.
namespace rig {
constexpr double pi = 3.14159265358979323846;
// Flip is measured in half-turns. Wrap without clamping either direction.
inline double wrapFlip(double v) { return std::remainder(v,2.0); }
inline bool faceDown(double v) { return std::cos(v*pi)<0; }
struct Vec {
    double x=0, y=0, z=0;
    Vec operator+(Vec b) const { return {x+b.x,y+b.y,z+b.z}; }
    Vec operator-(Vec b) const { return {x-b.x,y-b.y,z-b.z}; }
    Vec operator*(double s) const { return {x*s,y*s,z*s}; }
};
struct Quat { double w=1,x=0,y=0,z=0; };
inline Quat mul(Quat a, Quat b) {
    return {a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z,
        a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y,
        a.w*b.y-a.x*b.z+a.y*b.w+a.z*b.x,
        a.w*b.z+a.x*b.y-a.y*b.x+a.z*b.w};
}
inline Quat inverse(Quat q) { return {q.w,-q.x,-q.y,-q.z}; }
inline Quat normalized(Quat q) {
    double n=std::sqrt(q.w*q.w+q.x*q.x+q.y*q.y+q.z*q.z);
    if (!std::isfinite(n) || n<1e-9) return {};
    return {q.w/n,q.x/n,q.y/n,q.z/n};
}
inline Quat axis(Vec v,double a) {
    double s=std::sin(a/2); return {std::cos(a/2),v.x*s,v.y*s,v.z*s};
}
inline Quat yaw(double a) {return axis({0,1,0},a);}
inline Quat pitch(double a) {return axis({1,0,0},a);}
inline Quat euler(double y,double p,double r) {
    return mul(mul(yaw(y),pitch(p)),axis({0,0,1},r));
}
inline Vec rotate(Quat q,Vec v) {
    Quat r=mul(mul(q,{0,v.x,v.y,v.z}),inverse(q)); return {r.x,r.y,r.z};
}
inline Vec cross(Vec a,Vec b) {
    return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};
}
struct Prediction {
    Vec velocity, acceleration, angularVelocity, angularAcceleration;
};
// Pose rotations and prediction derivatives must use the same driver frame.
// Keep the physical head-centre translation, while rotating the orientation.
inline Prediction transformPrediction(Quat oldRotation,Quat newRotation,
    Vec headOffset,Vec v,Vec a,Vec omega,Vec alpha) {
    const Quat delta=mul(newRotation,inverse(oldRotation));
    const Vec oldLever=rotate(oldRotation,headOffset);
    const Vec newLever=rotate(newRotation,headOffset);
    Prediction out;
    out.angularVelocity=rotate(delta,omega);
    out.angularAcceleration=rotate(delta,alpha);
    out.velocity=v+cross(omega,oldLever)-cross(out.angularVelocity,newLever);
    out.acceleration=a+cross(alpha,oldLever)+cross(omega,cross(omega,oldLever))
        -cross(out.angularAcceleration,newLever)
        -cross(out.angularVelocity,cross(out.angularVelocity,newLever));
    return out;
}
// Manual look angles in the body frame, never the live optical frame.
// Continuous yaw: equivalent orientation in [-pi,pi], not a rotation limit.
inline double wrapLookYaw(double v) {return std::remainder(v,2*pi);}
// Same heading for a physical yaw turn and an equivalent joystick turn.
// Raw tracking remains unmodified; only body/hand-follow consumers use this.
inline double followingYaw(double physicalYaw,double manualYaw) {
    return std::remainder(physicalYaw+wrapLookYaw(manualYaw),2*pi);
}
// "Body stays" (head turn limit): the body never follows the head's yaw; the look stick
// may turn the head at most `limit` (radians) from the body. Returns the allowed change of
// the manual look yaw: it never takes the head further past the limit, and never moves it
// by itself (a real head already past the limit stays where it is; turning back always
// works). turn: the head's current turn from the body.
inline double limitLookTurn(double turn,double delta,double limit) {
    if(!std::isfinite(turn) || !std::isfinite(delta)) return 0;
    // A full turn each side (360°, the slider's maximum) is no limit: the head turns round
    // and round freely. (Counted, "front" after a full turn would block one direction.)
    if(limit>=2*pi-1e-9) return delta;
    const double next=turn+delta;
    if(std::fabs(next)<=limit || std::fabs(next)<=std::fabs(turn)) return delta;
    if(std::fabs(turn)>=limit) return 0;
    return (next>0?limit:-limit)-turn;
}
// Is the headset's pose known yet? SteamVR starts the controllers before the headset
// tracks: until then its position and facing are zero (the play area's centre and
// forward). update(): quality = this frame's headset pose: Tracked (valid and running),
// RotationOnly (valid, orientation only: a 3DoF headset, or a headset that lost its
// position), or None. Returns true once the pose has held that quality without a break
// for settleMs (tracked) or rotationOnlyMs (rotation only: at start-up a headset can
// report it before its tracking settles): its facing can be trusted. seen turns true at
// that moment, or noHeadMs after start without one, and stays true.
struct HeadTracking {
    enum Quality { None=0, RotationOnly=1, Tracked=2 };
    static constexpr unsigned long long settleMs=300, rotationOnlyMs=10000, noHeadMs=10000;
    unsigned long long since=0;
    int quality=None;
    bool seen=false;
    bool update(int q,unsigned long long now,unsigned long long start) {
        if(q!=quality) { quality=q; since=now; }
        const unsigned long long held=now>=since ? now-since : 0;
        const bool steady=(quality==Tracked && held>=settleMs) || (quality==RotationOnly && held>=rotationOnlyMs);
        if(steady || (now>=start && now-start>=noHeadMs)) seen=true;
        return steady;
    }
};
// "Body stays": the kept body facing. Captured from the head's facing (following) only
// while the headset is steadily tracked (steady), when the switch is on and the facing is
// not kept yet, or on a master reset (recenter, which waits for a tracked headset).
// Off or headset gone: nothing kept.
// Returns true when it took the facing this frame.
inline bool keepBodyFacing(bool connected,bool stays,bool steady,double following,
                           double& yaw,bool& valid,bool& recenter) {
    if(!connected || !stays) { valid=false; recenter=false; return false; }
    if((!valid || recenter) && steady) { yaw=following; valid=true; recenter=false; return true; }
    return false;
}
// Twist of q about +Y (swing-twist decomposition): a head's turn, unaffected by nodding.
// previous for a half turn about a horizontal axis (undefined).
inline double twistAboutY(Quat q,double previous) {
    if(q.w*q.w+q.y*q.y<1e-8)return previous;
    return wrapLookYaw(2*std::atan2(q.y,q.w));
}
// The head's turn counted on past half a turn (a head-turn limit can be up to a full turn
// each side): previous plus the shortest change to this frame's twist (-pi..pi).
inline double continueTurn(double previous,double twist) {
    if(!std::isfinite(previous)) return twist;
    return previous+wrapLookYaw(twist-previous);
}
// The head's turn from the body, for the look-stick limit: the look stick's yaw, exactly,
// with every turn it made (look), plus the real head's turn from the body (real: the real
// headset, without the look, in the body's frame; followed from frame to frame, since a
// real neck never jumps half a turn). Kept apart, a reset, a lie-down or a full turn of
// the stick can never leave or lose whole turns in the count.
struct HeadTurn {
    double look=0, real=0;
    double total() const { return look+real; }
    void follow(Quat realInBody) { real=continueTurn(real,twistAboutY(realInBody,wrapLookYaw(real))); }
    // Counted afresh (the body's facing was just taken from the head, or "body stays" is
    // off): only the visible turn counts, no whole turns.
    void restart(Quat realInBody,double wrappedLook) { real=twistAboutY(realInBody,0); look=wrappedLook; }
};
// The back's long axis (hips to head) in the body's yaw frame, at a lean.
inline Vec backAxis(double lean) {return rotate(pitch(lean*pi/2),{0,1,0});}
// The body turned over by flip half-turns about the back's axis at a lean: the turn a
// fixed (lean, flip) pair describes. Body frame (before the yaw).
inline Quat flipTurn(double lean,double flip) {return axis(backAxis(lean),flip*pi);}
// Turning over a little more, about the back's axis as it is now (turn applied).
// Later leans then bend the back in the turned body's own frame.
inline Quat turnFurther(Quat turn,double lean,double halfTurns) {
    return normalized(mul(axis(rotate(turn,backAxis(lean)),halfTurns*pi),turn));
}
// The angle of a turn (0..pi), and the same turn scaled to a fraction t of it (same axis).
inline double turnAngle(Quat q) {
    const double s=std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z);
    return 2*std::atan2(s,std::fabs(q.w));
}
inline Quat scaleTurn(Quat q,double t) {
    if(q.w<0) q={-q.w,-q.x,-q.y,-q.z};
    const double s=std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z);
    if(s<1e-12 || t<=0) return {};
    return axis({q.x/s,q.y/s,q.z/s},2*std::atan2(s,q.w)*t);
}
inline Quat headLook(double y,double p) {return mul(yaw(wrapLookYaw(y)),pitch(p));}
// Conjugate by a stable BODY frame: yaw uses the same longitudinal Y axis
// as flip, including when reclined. The incoming physical HMD rotation is
// intentionally absent. Apply this only to the HMD tracking transform.
inline Quat bodyHeadLook(Quat body,double y,double p) {
    return normalized(mul(mul(body,headLook(y,p)),inverse(body)));
}
inline Vec headLookShift(Quat base,Quat full,Vec baseAnchor,Vec lookAnchor,Vec offset) {
    return baseAnchor-rotate(base,baseAnchor)+rotate(base,lookAnchor)
        -rotate(full,lookAnchor)+offset;
}
inline double advanceLookYaw(double angle,double delta) {
    return wrapLookYaw(angle+delta);
}
// Analytic velocity easing: timestep-independent for a constant input target.
inline Vec smoothMove(Vec& velocity,Vec target,double dt) {
    if(dt<=0)return {};
    constexpr double tau=.025;
    const double fade=std::exp(-dt/tau);
    Vec previous=velocity;
    velocity=target+(previous-target)*fade;
    return target*dt+(previous-target)*(tau*(1-fade));
}
inline Vec around(Quat q,Vec p,Vec pivot) {return pivot+rotate(q,p-pivot);}
inline double heading(Quat q,double previous) {
    Vec f=rotate(q,{0,0,1});
    if (f.x*f.x+f.z*f.z>0.0001) return std::atan2(f.x,f.z);
    // Keep the previous heading at the straight-up/down singularity.
    return previous;
}
// A constant tracking-space transform. Physical motion uses the same
// rotation as orientation; synthetic translation never depends on live yaw.
inline Vec trackingPosition(Vec physical,Vec anchor,Vec offset,Quat rotation) {
    return anchor+offset+rotate(rotation,physical-anchor);
}
inline double dot(Vec a,Vec b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
inline double vecLength(Vec v) {return std::sqrt(dot(v,v));}
inline Vec unit(Vec v,Vec fallback) {double n=vecLength(v);return n>1e-8?v*(1/n):fallback;}
// Two-segment knee target. A pole selects the bend plane; feet remain authoritative.
// Unreachable feet get a straight-leg best effort, not a hidden foot relocation.
inline Vec kneeBetween(Vec hip,Vec foot,Vec pole,double thigh,double shin) {
    Vec delta=foot-hip;double distance=vecLength(delta);
    Vec axis=unit(delta,{0,-1,0});
    double d=distance;
    if(d>thigh+shin)d=thigh+shin;
    if(d<std::fabs(thigh-shin))d=std::fabs(thigh-shin);
    if(d<1e-6)d=1e-6;
    double along=(thigh*thigh-shin*shin+d*d)/(2*d);
    double h2=thigh*thigh-along*along;
    Vec bend=pole-axis*dot(pole,axis);
    if(vecLength(bend)<1e-6) {
        Vec fallback=std::fabs(axis.z)<.9?Vec{0,0,-1}:Vec{1,0,0};
        bend=fallback-axis*dot(fallback,axis);
    }
    return hip+axis*along+unit(bend,{1,0,0})*std::sqrt(h2>0?h2:0);
}
// Captured in the body's leg frame, so physical movement and body posing
// carry the articulated leg without changing its joint angles.
struct KneeFold {
    bool active=false;
    double scale=1;
    Vec knee, shin, hinge;
    Vec footEdit, footAngles;
    Quat footRotation, kneeRotation;
};
inline double clampCos(double x){return x<-1?-1:x>1?1:x;}
inline Quat between(Vec a,Vec b) {
    a=unit(a,{0,-1,0});b=unit(b,a);
    double d=dot(a,b);
    if(d<-.999999) {
        Vec v=cross(a,std::fabs(a.x)<.9?Vec{1,0,0}:Vec{0,0,1});
        return axis(unit(v,{0,1,0}),pi);
    }
    Vec v=cross(a,b);return normalized({1+d,v.x,v.y,v.z});
}
inline Vec hingeFor(Vec thigh,Vec shin,Quat foot) {
    Vec v=cross(thigh,shin);
    if(vecLength(v)>1e-7)return unit(v,{1,0,0});
    Vec axisThigh=unit(thigh,{0,-1,0});
    // At a straight knee there is no geometric hinge. Use the rolled foot's
    // up direction, with a small forward bias for an unrolled standing foot.
    Vec toward=rotate(foot,{0,1,-.1});
    toward=toward-axisThigh*dot(toward,axisThigh);
    v=cross(axisThigh,toward);
    if(vecLength(v)<1e-7)v=cross(axisThigh,{0,0,1});
    return unit(v,{1,0,0});
}
// Live standing floor in raw coordinates: dot(normal, point) + d = 0.
// Calibration changes only a shared vertical translation, never body scale.
struct FloorPlane { Vec normal{0,1,0}; double d=0; };
inline bool floorCalibration(Vec rawHead,double scale,FloorPlane floor,double& shift) {
    const auto n=floor.normal;
    const double length2=dot(n,n);
    if(!std::isfinite(rawHead.x)||!std::isfinite(rawHead.y)||!std::isfinite(rawHead.z)||
       !std::isfinite(length2)||!std::isfinite(floor.d)||!std::isfinite(scale)||
       scale<.3||scale>2||std::fabs(length2-1)>.01||n.y<.98)return false;
    const double height=dot(n,rawHead)+floor.d;
    // A virtual HMD may legitimately start at or below the standing floor.
    // Its initial height is an origin offset, not a tracking-quality test.
    // The caller still requires a fresh, connected, fully tracked pose.
    if(!std::isfinite(height))return false;
    // Neutral standing feet, ignoring intentional pose/manual edits and any old
    // calibration. Repeated clicks at one physical position are idempotent.
    const Vec neutralFeet=rawHead+Vec{0,-1.60*scale,0};
    const double correction=-(dot(n,neutralFeet)+floor.d)/n.y;
    if(!std::isfinite(correction))return false;
    shift=correction;return true;
}
// Calibration is a session reference, not part of an avatar pose slot.
struct StandingCalibration {
    bool active=false;
    double referenceY=0, shiftY=0;
    unsigned long long revision=0;
};
inline Vec standingHead(Vec physical,const StandingCalibration& c) {
    if(c.active)physical.y=c.referenceY;
    return physical;
}
// Absolute tracking-space metres; body height supplies the unmeasured head/neck span.
struct BodyDimensions {
    double height=1.68, shoulderWidth=.36, shoulderHeight=.20;
    double thigh=.37, shin=.55, torso=.33, leftArm=.65, rightArm=.65, footOffset=0;
    double headSpan() const { return height*1.60/1.68; }
    double hipDepth() const { return headSpan()-footOffset-thigh-shin; }
    double chestDepth() const { return hipDepth()-torso; }
    bool valid() const {
        const double values[]={height,shoulderWidth,shoulderHeight,thigh,shin,torso,leftArm,rightArm,footOffset};
        for(double v:values)if(!std::isfinite(v))return false;
        return height>=1 && height<=2.2 && shoulderWidth>=.15 && shoulderWidth<=.8 &&
            shoulderHeight>=0 && shoulderHeight<=.4 && thigh>=.15 && thigh<=.8 &&
            shin>=.15 && shin<=.8 && torso>=.1 && torso<=.7 &&
            leftArm>=.2 && leftArm<=1.2 && rightArm>=.2 && rightArm<=1.2 &&
            footOffset>=0 && footOffset<=.2 && chestDepth()>=shoulderHeight+.03;
    }
    bool same(const BodyDimensions& b) const {
        return height==b.height && shoulderWidth==b.shoulderWidth && shoulderHeight==b.shoulderHeight &&
            thigh==b.thigh && shin==b.shin && torso==b.torso && leftArm==b.leftArm &&
            rightArm==b.rightArm && footOffset==b.footOffset;
    }
};
struct Input {
    Vec physicalHead, manual;
    BodyDimensions dimensions; bool customDimensions=false;
    double yaw=0, scale=1, lean=0, flip=0, bend=0, lookPitch=0, lookYaw=0;
    bool snap=false, connected=true;
    // Turning over, accumulated in the body's yaw frame (rig::turnFurther). When not
    // valid, the turn is flipTurn(lean, flip).
    Quat turnLocal; bool turnValid=false;
    bool hipHeadXZFollow=false, autoKnees=true;
    Vec headShift; // a further shift of the head alone (world), taken before the short lean
    double kneeSwivel[2]{}, kneeBend[2]{-1,-1}; // radians; -1 = foot-driven bend
    KneeFold kneeFold[2];
    Vec kneeControl[2]; // per-frame swivel and fold increments in radians
    Quat snapReference;
    Vec reachOffset;
    Quat reachRotation;
    Quat bendReference;
    bool bendReferenceValid=false;
    bool successiveShortArcs=false; // false: first arc then tangent; true: joined arcs
    double offsets[6][6]{};
};
struct Output {
    Vec head, headOffset, tracker[6];
    KneeFold kneeFold[2];
    double kneeBend[2]{};
    Vec kneeFootAdjustment[2]; // foot-edit coordinates for continuous handoff
    Quat headRotation, upperRotation, trackerRotation[6];
};
inline Output build(const Input& in) {
    Output out;
    const Quat y=yaw(in.yaw);
    const double span=in.customDimensions?in.dimensions.headSpan():1.60*in.scale;
    const double footLift=in.customDimensions?in.dimensions.footOffset:0;
    const double thighLength=in.customDimensions?in.dimensions.thigh:.37*in.scale;
    const double shinLength=in.customDimensions?in.dimensions.shin:.55*in.scale;
    const double hipDepth=span-footLift-thighLength-shinLength;
    const double chestDepth=in.customDimensions?in.dimensions.chestDepth():.35*in.scale;
    // Lean: the back turns about the hips, backward (recline, +1 = lying on the back)
    // or forward (bend, -1 = a full bow). The hips and legs never move with it.
    const double theta=in.lean*pi/2;
    const Quat reclined=mul(y,pitch(theta));
    const Quat turn=normalized(mul(mul(y,in.turnValid?in.turnLocal:flipTurn(in.lean,in.flip)),inverse(y)));
    const Quat upper=mul(turn,reclined);
    Vec root=in.physicalHead+in.manual;
    const bool snapGeom=in.snap;
    const Quat backTurn=mul(mul(y,pitch(theta)),inverse(y)); // world rotation of the back
    const Vec backPivot=root+Vec{0,-hipDepth+in.offsets[0][1],0};
    const double followY=(in.connected && !snapGeom)
        ? in.offsets[0][1]+in.offsets[1][1] : 0;
    // headPre: the head before turning over. pivot: a point of the back's axis that
    // stays put while the body turns over (the hips' end of the back).
    Vec headPre, pivot;
    if (!snapGeom) {
        pivot=backPivot;
        headPre=pivot+rotate(backTurn,(root+Vec{0,followY,0})-pivot);
    } else {
        // Standing floor is head - 1.60*scale. Leave 0.15*scale
        // clearance for lateral trackers throughout a side roll.
        const Vec pillow=root+rotate(y,{0,-span+.15*in.scale,.55*in.scale});
        const Vec hipPivot=pillow-rotate(mul(y,pitch(pi/2)),{0,hipDepth,0});
        pivot=hipPivot;
        headPre=hipPivot+rotate(reclined,{0,hipDepth,0});
    }
    // Hip follow: the head follows the hips' left/right and forward/back move. Take that
    // shift (and the head's own kept shift, headShift: e.g. hip follow turned off after
    // moving the hips) before the short lean, so the lean bends about the head where it really is;
    // the chest (which carries the hips' move too) then bends about the same point and
    // the arms stay with the body.
    const Vec hipShift=(in.hipHeadXZFollow && in.connected)
        ? rotate(turn,rotate(y,{in.offsets[0][0],0,in.offsets[0][2]})) : Vec{};
    const Vec headBeforeBend=around(turn,headPre,pivot)+hipShift+in.headShift;
    // The legs' frame: upright, or lying flat on the floor during a lie-down snap.
    const Quat legBase=snapGeom?mul(y,pitch(pi/2)):y;
    const double depths[6]={-hipDepth,-chestDepth,-span+footLift,-span+footLift,-hipDepth-thighLength,-hipDepth-thighLength};
    // A reach starts in the current VIEW frame, including physical head tilt
    // and manual look, rather than the torso's pre-look frame. Capture this
    // frame once at neutral so the generated motion cannot feed back into it.
    const Quat reachedUpper=mul(in.reachRotation,upper);
    const Vec reachStart=headBeforeBend+in.reachOffset;
    const Quat reachFrame=in.bendReferenceValid?in.bendReference:reachedUpper;
    // Both paths share the first arc. Joined arcs continue its rotation about
    // the same captured pivot; tangent mode stops rotating at the first endpoint.
    // One signed progress value makes the whole path reversible with the stick.
    const double arcBend=(!in.successiveShortArcs && in.bend < -1) ? -1 : in.bend;
    const double extension=(!in.successiveShortArcs && in.bend < -1) ? (-in.bend-1)*.50*in.scale*1.05 : 0;
    const Vec reachExtension=rotate(reachFrame,{0,-std::sin(1.05)*extension,-std::cos(1.05)*extension});
    const Quat bend=mul(mul(reachFrame,pitch(arcBend*1.05)),inverse(reachFrame));
    const Vec shortPivot=reachStart-rotate(reachFrame,{0,.50*in.scale,0});
    out.head=around(bend,reachStart,shortPivot)+reachExtension;
    out.upperRotation=mul(bend,reachedUpper);
    for(int i=0;i<6;++i) {
        const double side=i<2 ? 0 : (i%2==0 ? -.12 : .12)*in.scale;
        const Vec def{side,depths[i],0};
        Vec pos;
        Quat orient;
        Vec edit{in.offsets[i][0],in.offsets[i][1],in.offsets[i][2]};
        if(i==1) edit=edit+Vec{in.offsets[0][0],in.offsets[0][1],in.offsets[0][2]};
        bool editApplied=false;
        if(!snapGeom) {
            // Hips and legs keep their pose; the chest turns with the back about the hips.
            const Vec upright=root+rotate(y,def)+rotate(y,edit);
            const Vec hip=root+Vec{0,-hipDepth,0}+rotate(y,{in.offsets[0][0],in.offsets[0][1],in.offsets[0][2]});
            if(i<2) {pos=hip+rotate(backTurn,upright-hip);orient=reclined;}
            else {pos=upright;orient=y;}
            editApplied=true;
        } else {
            if(i<2) {pos=headPre+rotate(reclined,def);orient=reclined;}
            else {
                const Vec pillow=root+rotate(y,{0,-span+.15*in.scale,.55*in.scale});
                orient=mul(y,pitch(pi/2));
                pos=pillow+rotate(orient,def);
            }
        }
        if(!editApplied) pos=pos+rotate(y,edit);
        pos=around(turn,pos,pivot);
        orient=mul(turn,mul(orient,euler(in.offsets[i][3],in.offsets[i][4],in.offsets[i][5])));
        if(i==1) {
            pos=around(in.reachRotation,pos,headBeforeBend)+in.reachOffset;
            pos=around(bend,pos,shortPivot)+reachExtension;
            orient=mul(bend,mul(in.reachRotation,orient));
        }
        out.tracker[i]=pos;
        out.trackerRotation[i]=normalized(orient);
    }
    if(in.autoKnees && in.connected) for(int leg=0;leg<2;++leg) {
        const int footIndex=2+leg,kneeIndex=4+leg;
        double edited=0;
        for(int a=0;a<3;++a) edited+=std::fabs(in.offsets[0][a])+std::fabs(in.offsets[footIndex][a]);
        const double side=leg==0?-1.:1.;
        const Quat legFrame=mul(turn,legBase);
        const Vec hip=out.tracker[0]+rotate(legFrame,{side*.12*in.scale,0,0});
        const double thigh=thighLength,shin=shinLength;
        const Vec originalFoot=out.tracker[footIndex];
        const Vec legAxis=unit(originalFoot-hip,rotate(legFrame,{0,-1,0}));
        double cosine=(dot(originalFoot-hip,originalFoot-hip)-thigh*thigh-shin*shin)/(2*thigh*shin);
        if(cosine>1)cosine=1;if(cosine<-1)cosine=-1;
        out.kneeBend[leg]=std::acos(cosine);
        if(in.kneeBend[leg]>=0) {
            double bend=in.kneeBend[leg];if(bend>pi-.03)bend=pi-.03;
            out.kneeBend[leg]=bend;
            const double distance=std::sqrt(thigh*thigh+shin*shin+2*thigh*shin*std::cos(bend));
            out.tracker[footIndex]=hip+legAxis*distance;
            out.kneeFootAdjustment[leg]=rotate(inverse(y),rotate(inverse(turn),out.tracker[footIndex]-originalFoot));
        }
        if(edited<1e-8 && std::fabs(in.kneeSwivel[leg])<1e-8 && in.kneeBend[leg]<0)
            continue; // retain unedited neutral/snap geometry

        // Crossing a foot inward gradually opens its knee outward. A foot
        // pulled back on its own keeps a forward/upward knee for raised-knee sitting.
        double inward=-side*rotate(inverse(legFrame),out.tracker[footIndex]-hip).x/(.22*in.scale);
        if(inward<0)inward=0;if(inward>1)inward=1;
        Vec pole=rotate(legFrame,{side*inward,0,-(1-inward)});
        // Existing knee XYZ controls now bias the bend plane, instead of
        // disconnecting the knee from its hip and foot.
        pole=pole+rotate(y,{in.offsets[kneeIndex][0]*4/in.scale,
            in.offsets[kneeIndex][1]*4/in.scale,in.offsets[kneeIndex][2]*4/in.scale});
        pole=rotate(axis(legAxis,in.kneeSwivel[leg]),pole);
        out.tracker[kneeIndex]=kneeBetween(hip,out.tracker[footIndex],pole,thigh,shin);
    }
    for(int leg=0;leg<2;++leg) {
        KneeFold state=in.kneeFold[leg];
        out.kneeFold[leg]=state;
        const Vec control=in.kneeControl[leg];
        if(!in.connected || (!state.active && std::fabs(control.x)+std::fabs(control.y)<1e-12))continue;
        const int fi=2+leg,ki=4+leg;
        const Quat frame=mul(turn,legBase), invFrame=inverse(frame);
        const Vec hip=out.tracker[0]+rotate(frame,{(leg==0?-.12:.12)*in.scale,0,0});
        const Vec edit{in.offsets[fi][0],in.offsets[fi][1],in.offsets[fi][2]};
        const Vec angles{in.offsets[fi][3],in.offsets[fi][4],in.offsets[fi][5]};
        if(!state.active) {
            state.active=true;state.scale=in.scale;
            state.knee=rotate(invFrame,out.tracker[ki]-hip);
            state.shin=rotate(invFrame,out.tracker[fi]-out.tracker[ki]);
            state.footRotation=mul(invFrame,out.trackerRotation[fi]);
            state.kneeRotation=mul(invFrame,out.trackerRotation[ki]);
            state.hinge=hingeFor(state.knee,state.shin,state.footRotation);
            state.footEdit=edit;state.footAngles=angles;
        }
        if(state.scale>1e-8 && state.scale!=in.scale){double ratio=in.scale/state.scale;state.knee=state.knee*ratio;state.shin=state.shin*ratio;}
        state.scale=in.scale;
        if(in.customDimensions) {
            state.knee=unit(state.knee,{0,-1,0})*thighLength;
            state.shin=unit(state.shin,{0,-1,0})*shinLength;
        }
        const Vec editDelta=edit-state.footEdit;
        if(vecLength(editDelta)>1e-10) {
            // Direct foot edits resume from the actual folded endpoint.
            const Vec foot=state.knee+state.shin+rotate(invFrame,rotate(turn,rotate(y,editDelta)));
            const Vec knee=kneeBetween({},foot,state.knee,vecLength(state.knee),vecLength(state.shin));
            const Vec shin=foot-knee;
            const Quat change=between(state.shin,shin);
            state.footRotation=normalized(mul(change,state.footRotation));
            state.kneeRotation=normalized(mul(change,state.kneeRotation));
            state.knee=knee;state.shin=shin;
            state.hinge=hingeFor(knee,shin,state.footRotation);
        }
        // Preserve ordinary foot yaw/pitch/roll editing after the fold starts.
        const Quat editRotation=mul(euler(angles.x,angles.y,angles.z),
            inverse(euler(state.footAngles.x,state.footAngles.y,state.footAngles.z)));
        state.footRotation=normalized(mul(editRotation,state.footRotation));
        const Vec thighAxis=unit(state.knee,{0,-1,0});
        const Quat swivel=axis(thighAxis,control.x);
        state.shin=rotate(swivel,state.shin);state.hinge=rotate(swivel,state.hinge);
        state.footRotation=normalized(mul(swivel,state.footRotation));
        state.kneeRotation=normalized(mul(swivel,state.kneeRotation));
        const double angle=std::acos(clampCos(dot(thighAxis,unit(state.shin,thighAxis))));
        double target=angle+control.y;if(target<0)target=0;if(target>pi-.03)target=pi-.03;
        const Quat fold=axis(state.hinge,target-angle);
        state.shin=rotate(fold,state.shin);
        state.footRotation=normalized(mul(fold,state.footRotation));
        state.kneeRotation=normalized(mul(fold,state.kneeRotation));
        state.footEdit=edit;state.footAngles=angles;
        out.tracker[ki]=hip+rotate(frame,state.knee);
        out.tracker[fi]=out.tracker[ki]+rotate(frame,state.shin);
        out.trackerRotation[fi]=normalized(mul(frame,state.footRotation));
        out.trackerRotation[ki]=normalized(mul(frame,state.kneeRotation));
        out.kneeBend[leg]=target;
        out.kneeFold[leg]=state;
    }
    // (Hip follow's head shift is already in out.head: see hipShift.)
    out.headOffset=out.head-in.physicalHead;
    const Quat view=mul(upper,pitch(in.lookPitch));
    // A floor snap begins face-up even if the physical headset was already
    // tilted. Subsequent physical head motion remains a relative adjustment.
    out.headRotation=in.snap
        ? mul(mul(yaw(in.lookYaw),view),inverse(in.snapReference))
        : mul(mul(view,inverse(y)),yaw(in.lookYaw));
    out.headRotation=normalized(mul(bend,mul(in.reachRotation,out.headRotation)));
    return out;
}
} // namespace rig
