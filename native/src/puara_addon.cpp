// N-API binding around puara-gestures, so puara-server can drive the real C++
// descriptors instead of the JS ports in src/shared/gestures.js.
//
// One `Bank` per connected phone. The bridge hands it a frame of raw sensor and
// touch data at its tick and gets back every descriptor's outputs, which it then
// emits over OSC and publishes for the dashboard. The descriptors time
// themselves from the C++ monotonic clock, so a Bank must be fed in real time —
// this is a live test bench, not an offline batch runner.
//
// What is wired and what is not is decided by what a phone browser can actually
// measure. Phones have a magnetometer, but browsers do not give web pages its
// raw vector, which rules out Heading, Tilt and Roll. Phones have no pressure
// sensor, which rules out Breath. The orientation the browser fuses from the
// phone's sensors (the deviceorientation angles) drives Pointer, its dome and
// screen projections, and Sweep.

#include <napi.h>
#include <puara/gestures.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <type_traits>

namespace {

// Matches GRAVITY_ALPHA in src/clients/player.js: browsers expose
// `acceleration` (gravity-free) unreliably, so the gravity vector is low-passed
// out of `accelerationIncludingGravity` instead. Done here rather than on the
// phone so the addon takes exactly what the browser reported.
constexpr double kGravityAlpha = 0.03;

double numberAt(const Napi::Object& object, const char* key, double fallback)
{
  Napi::Value value = object.Get(key);
  return value.IsNumber() ? value.As<Napi::Number>().DoubleValue() : fallback;
}

// Overwrites `target` only when the key holds a number, so a partial params
// object leaves the rest of the tuning alone. A negative number for an
// unsigned member (a time in milliseconds) reads as 0.
template <typename T>
void readInto(const Napi::Object& object, const char* key, T& target)
{
  double value = numberAt(object, key, static_cast<double>(target));
  if constexpr(std::is_unsigned_v<T>)
    value = std::max(0.0, value);
  target = static_cast<T>(value);
}

// True when the key holds a number other than 0.
bool flagAt(const Napi::Object& object, const char* key, bool fallback)
{
  return numberAt(object, key, fallback ? 1.0 : 0.0) != 0.0;
}

// Reads a [x, y, z] array into out[length], leaving it untouched if absent.
void vectorAt(const Napi::Object& object, const char* key, double* out, int length)
{
  Napi::Value value = object.Get(key);
  if(!value.IsArray())
    return;
  Napi::Array array = value.As<Napi::Array>();
  for(int i = 0; i < length && i < static_cast<int>(array.Length()); i++)
  {
    Napi::Value entry = array.Get(i);
    if(entry.IsNumber())
      out[i] = entry.As<Napi::Number>().DoubleValue();
  }
}

void pairAt(const Napi::Array& array, uint32_t index, double* out)
{
  Napi::Value entry = array.Get(index);
  if(!entry.IsArray())
    return;
  Napi::Array pair = entry.As<Napi::Array>();
  for(uint32_t i = 0; i < 2 && i < pair.Length(); i++)
  {
    Napi::Value value = pair.Get(i);
    if(value.IsNumber())
      out[i] = value.As<Napi::Number>().DoubleValue();
  }
}

double magnitude(const double* v)
{
  return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

// A JS object under construction. Chainable so a descriptor's outputs read as
// its list of names and values, not as a wall of Napi::…::New.
class Fields
{
public:
  explicit Fields(Napi::Env env)
      : env_(env)
      , object_(Napi::Object::New(env))
  {
  }

  Fields& num(const char* key, double value)
  {
    object_.Set(key, Napi::Number::New(env_, value));
    return *this;
  }

  Fields& flag(const char* key, bool value)
  {
    object_.Set(key, Napi::Boolean::New(env_, value));
    return *this;
  }

  Fields& vec(const char* key, const puara_gestures::Coord3D& v)
  {
    return vec(key, v.x, v.y, v.z);
  }

  Fields& vec(const char* key, double x, double y)
  {
    Napi::Array array = Napi::Array::New(env_, 2);
    array.Set(0u, Napi::Number::New(env_, x));
    array.Set(1u, Napi::Number::New(env_, y));
    object_.Set(key, array);
    return *this;
  }

  Fields& vec(const char* key, double x, double y, double z)
  {
    Napi::Array array = Napi::Array::New(env_, 3);
    array.Set(0u, Napi::Number::New(env_, x));
    array.Set(1u, Napi::Number::New(env_, y));
    array.Set(2u, Napi::Number::New(env_, z));
    object_.Set(key, array);
    return *this;
  }

  Fields& group(const char* key, const Fields& child)
  {
    object_.Set(key, child.object_);
    return *this;
  }

  Napi::Object object() const { return object_; }

private:
  Napi::Env env_;
  Napi::Object object_;
};

class Bank : public Napi::ObjectWrap<Bank>
{
public:
  static Napi::Function Init(Napi::Env env)
  {
    return DefineClass(
        env, "Bank",
        {
            InstanceMethod<&Bank::Update>("update"),
            InstanceMethod<&Bank::SetParams>("setParams"),
            InstanceMethod<&Bank::Anchor>("anchor"),
        });
  }

  explicit Bank(const Napi::CallbackInfo& info)
      : Napi::ObjectWrap<Bank>(info)
  {
    // Defaults tuned for a phone reporting m/s^2 and deg/s, rather than the
    // library's own, which assume an ESP32 instrument's ranges. Mirrored by
    // NATIVE_PARAMS in src/shared/native-gestures.js.
    impact_.threshold = 18.0;
    impact_.releaseThreshold = 12.0;
    impact_.minInterval = 120;
    envelope_.attack = 0.5;
    envelope_.release = 0.05;
    stillness_.threshold = 0.4;
    stillness_.settleTime = 700;
    segmenter_.onThreshold = 1.2;
    segmenter_.offThreshold = 0.6;
    segmenter_.minActiveSamples = 3;
    segmenter_.minSilentSamples = 5;
    freefall_.threshold = 3.0;
    spin_.x.deadzone = 5.0;
    spin_.y.deadzone = 5.0;
    spin_.z.deadzone = 5.0;
    rhythm_.threshold = 1;
    ribbon_.tapMaxTime = 250.0;
    // A phone held in the hand, on an 18 m dome seen from its centre, and a
    // 1.6 m by 0.9 m screen 2 m in front of the hand.
    pointer_.smoothing = 0.05;
    dome_.radius = 9.0;
    dome_.fov = 180.0;
    screen_.center = {0.0, 2.0, 0.0};
    screen_.width = 1.6;
    screen_.height = 0.9;
    // Sweep reads the pointing elevation in degrees: a raise or a drop of the
    // arm by 54 degrees within 0.6 s.
    sweep_.threshold = 54.0;
    sweep_.windowMs = 600;
    sweep_.smoothMs = 120;
    sweep_.minInterval = 800;

    if(info.Length() > 0 && info[0].IsObject())
      applyParams(info[0].As<Napi::Object>());
  }

private:
  // Every settable constant, so the dashboard can retune a descriptor live the
  // way it already retunes the JS ports. Names match the C++ members.
  void applyParams(const Napi::Object& params)
  {
    readInto(params, "impactThreshold", impact_.threshold);
    readInto(params, "impactReleaseThreshold", impact_.releaseThreshold);
    readInto(params, "impactMinInterval", impact_.minInterval);
    readInto(params, "envelopeAttack", envelope_.attack);
    readInto(params, "envelopeRelease", envelope_.release);
    readInto(params, "stillnessThreshold", stillness_.threshold);
    readInto(params, "stillnessSettleTime", stillness_.settleTime);
    readInto(params, "segmenterOnThreshold", segmenter_.onThreshold);
    readInto(params, "segmenterOffThreshold", segmenter_.offThreshold);
    readInto(params, "freefallThreshold", freefall_.threshold);
    readInto(params, "rhythmSmoothing", rhythm_.smoothing);
    readInto(params, "rhythmTimeout", rhythm_.timeout);
    readInto(params, "ribbonTapMaxTime", ribbon_.tapMaxTime);
    readInto(params, "ribbonTapMaxTravel", ribbon_.tapMaxTravel);

    // One control per 3-axis descriptor: the phone has no reason to tune an axis
    // on its own, and the dashboard would need three widgets to say so.
    const double deadzone = numberAt(params, "spinDeadzone", spin_.x.deadzone);
    spin_.x.deadzone = spin_.y.deadzone = spin_.z.deadzone = deadzone;

    // shake/jab/button keep the names the dashboard already uses for the JS ports
    const double shakeThreshold = numberAt(params, "shakeThreshold", shake_.x.threshold);
    shake_.x.threshold = shake_.y.threshold = shake_.z.threshold = shakeThreshold;
    const double jabThreshold = numberAt(params, "jabThreshold", jab_.x.threshold);
    jab_.x.threshold = jab_.y.threshold = jab_.z.threshold = jabThreshold;

    readInto(params, "buttonCountInterval", button_.countInterval);
    readInto(params, "buttonHoldInterval", button_.holdInterval);

    // one refractory time for the three jab axes, like the threshold
    unsigned long jabMinInterval = jab_.x.minInterval;
    readInto(params, "jabMinInterval", jabMinInterval);
    jab_.x.minInterval = jab_.y.minInterval = jab_.z.minInterval = jabMinInterval;

    rhythm_.estimateTimeSignature
        = flagAt(params, "rhythmEstimateTimeSignature", rhythm_.estimateTimeSignature);

    // 0 points with the top edge of the phone (a remote control), 1 with its
    // back camera
    const bool camera = flagAt(params, "pointerAxis", pointer_.axis.z < -0.5);
    pointer_.axis = camera ? puara_gestures::Coord3D{0.0, 0.0, -1.0}
                           : puara_gestures::Coord3D{0.0, 1.0, 0.0};
    readInto(params, "pointerSmoothing", pointer_.smoothing);

    readInto(params, "domeRadius", dome_.radius);
    readInto(params, "domeFov", dome_.fov);
    readInto(params, "domeEyeX", dome_.eye.x);
    readInto(params, "domeEyeY", dome_.eye.y);
    readInto(params, "domeEyeZ", dome_.eye.z);

    // the screen faces the user, straight ahead of the hand
    readInto(params, "screenDistance", screen_.center.y);
    readInto(params, "screenWidth", screen_.width);
    readInto(params, "screenHeight", screen_.height);

    readInto(params, "sweepThreshold", sweep_.threshold);
    readInto(params, "sweepWindowMs", sweep_.windowMs);
    readInto(params, "sweepSmoothMs", sweep_.smoothMs);
    readInto(params, "sweepMinInterval", sweep_.minInterval);
    // 1 up only, -1 down only, 0 both
    const double watch = numberAt(params, "sweepWatch", static_cast<double>(sweep_.watch));
    sweep_.watch = watch > 0.5    ? puara_gestures::Sweep::Up
                   : watch < -0.5 ? puara_gestures::Sweep::Down
                                  : puara_gestures::Sweep::Both;
  }

  Napi::Value SetParams(const Napi::CallbackInfo& info)
  {
    if(info.Length() > 0 && info[0].IsObject())
      applyParams(info[0].As<Napi::Object>());
    return info.Env().Undefined();
  }

  // MultiTouch measures pinch/twist against a reference pair, which has to be
  // re-taken when a new two-finger gesture starts.
  Napi::Value Anchor(const Napi::CallbackInfo& info)
  {
    multitouch_.anchor();
    return info.Env().Undefined();
  }

  Napi::Value Update(const Napi::CallbackInfo& info)
  {
    Napi::Env env = info.Env();
    if(info.Length() < 1 || !info[0].IsObject())
      throw Napi::TypeError::New(env, "update(frame) expects an object");

    Napi::Object frame = info[0].As<Napi::Object>();

    double accel[3] = {0, 0, 0};
    double gyro[3] = {0, 0, 0};
    double orientation[3] = {0, 0, 0};
    vectorAt(frame, "accel", accel, 3);
    vectorAt(frame, "gyro", gyro, 3);
    vectorAt(frame, "orientation", orientation, 3);

    // seconds since the previous frame, for the pointer smoothing
    const auto now = std::chrono::steady_clock::now();
    const double dt
        = timed_ ? std::chrono::duration<double>(now - lastUpdate_).count() : 0.0;
    lastUpdate_ = now;
    timed_ = true;

    // gravity estimate, and the gravity-free acceleration the movement
    // descriptors actually want
    double linear[3] = {0, 0, 0};
    for(int i = 0; i < 3; i++)
    {
      if(!gravitySeeded_)
        gravity_[i] = accel[i];
      else
        gravity_[i] += (accel[i] - gravity_[i]) * kGravityAlpha;
      linear[i] = accel[i] - gravity_[i];
    }
    gravitySeeded_ = true;

    const puara_gestures::Coord3D movement{linear[0], linear[1], linear[2]};
    const double activity = magnitude(linear);

    // ## movement, from gravity-free acceleration
    shake_.update(movement);
    jab_.update(movement);
    envelope_.update(activity);
    impact_.update(activity);
    stillness_.update(activity);
    segmenter_.update(activity);
    derivative_.update(activity);

    // ## free-fall needs the total, including gravity: weightless is ~0
    freefall_.update(magnitude(accel));

    // ## rotation, straight from the gyroscope
    spin_.update(puara_gestures::Coord3D{gyro[0], gyro[1], gyro[2]});

    // ## orientation from acceleration alone (no raw magnetometer in a browser)
    tiltRoll_.update(puara_gestures::Coord3D{accel[0], accel[1], accel[2]});

    // ## pointing, from the deviceorientation angles [alpha, beta, gamma]
    // Alpha starts at an arbitrary heading, so the calibration matters. Buttons
    // named `centre` and `align` on the phone's surface (the constellation
    // surface has both) drive it. A press of `centre` gives the current
    // direction azimuth 0. Holding `align` freezes the output, and its release
    // maps the phone's aim onto the frozen cursor.
    pointer_.updateW3C(orientation[0], orientation[1], orientation[2], dt);
    bool centre = false;
    bool align = false;
    Napi::Value controls = frame.Get("controls");
    if(controls.IsObject())
    {
      centre = flagAt(controls.As<Napi::Object>(), "centre", false);
      align = flagAt(controls.As<Napi::Object>(), "align", false);
    }
    if(centre && !centreHeld_)
      pointer_.center(0.0);
    if(align && !alignHeld_)
      pointer_.beginAlign();
    else if(!align && alignHeld_)
      pointer_.endAlign();
    centreHeld_ = centre;
    alignHeld_ = align;

    dome_.update(pointer_.direction);
    screen_.update(pointer_.direction);

    // ## a raise or a drop of the arm, from the pointing elevation in degrees
    sweep_.update(pointer_.elevation);

    // ## touch
    Napi::Value touchesValue = frame.Get("touches");
    int touchCount = 0;
    double primary[2] = {0, 0};
    double secondary[2] = {0, 0};
    if(touchesValue.IsArray())
    {
      Napi::Array touches = touchesValue.As<Napi::Array>();
      touchCount = static_cast<int>(touches.Length());
      if(touchCount > 0)
        pairAt(touches, 0, primary);
      if(touchCount > 1)
        pairAt(touches, 1, secondary);
    }

    const bool touched = touchCount > 0;
    // The touch surface as a button, which is also what drives the rhythm
    // descriptor: a phone has no discrete key to tap.
    button_.update(touched ? 1 : 0);
    rhythm_.update(button_.tap > 0 ? 1 : 0);
    ribbon_.update(primary[0], touched);
    brushRubX_.update(primary[0]);
    brushRubY_.update(primary[1]);

    if(touchCount > 1)
    {
      if(!pairHeld_)
      {
        // reset() rather than anchor(): anchoring here would capture the
        // reference geometry *before* the first update of this pair has computed
        // one, pinning `scale` to a zero reference for the whole gesture.
        // update() takes the reference itself on the first frame after a reset.
        multitouch_.reset();
        pairHeld_ = true;
      }
      multitouch_.update(
          puara_gestures::Coord2D{primary[0], primary[1]},
          puara_gestures::Coord2D{secondary[0], secondary[1]});
    }
    else
    {
      pairHeld_ = false;
    }

    return describe(env, touchCount);
  }

  // One object per tick. Keys are the OSC leaf names the bridge emits, so the
  // namespace and this function are read side by side.
  Napi::Object describe(Napi::Env env, int touchCount)
  {
    const auto shake = shake_.current_value();
    const auto jab = jab_.current_value();

    Fields out(env);
    out.vec("shake", shake.x, shake.y, shake.z)
        .vec("jab", jab.x, jab.y, jab.z)
        // The jab events (one trigger per jab). `jab` above keeps the address
        // of the JS port it is compared with.
        .group(
            "jabEvent",
            Fields(env)
                .flag("trigger", jab_.triggered())
                .num("strongest", jab_.strongest())
                .num("magnitude", jab_.magnitude())
                .vec("direction", jab_.x.direction, jab_.y.direction, jab_.z.direction)
                .vec("intensity", jab_.x.intensity, jab_.y.intensity, jab_.z.intensity)
                .vec("count", jab_.x.count, jab_.y.count, jab_.z.count))
        .num("envelope", envelope_.current_value())
        .group(
            "impact", Fields(env)
                          .flag("strike", impact_.strike)
                          .num("intensity", impact_.intensity)
                          .num("count", impact_.count))
        .group(
            "stillness", Fields(env)
                             .flag("still", stillness_.still)
                             .flag("settled", stillness_.settled)
                             .num("stillTime", stillness_.stillTime))
        .group(
            "segmenter", Fields(env)
                             .flag("active", segmenter_.active)
                             .flag("onset", segmenter_.onset)
                             .flag("offset", segmenter_.offset)
                             .num("duration", segmenter_.duration)
                             .num("count", segmenter_.count))
        .group(
            "freefall", Fields(env)
                            .flag("freefall", freefall_.freefall)
                            .flag("onset", freefall_.onset)
                            .flag("landed", freefall_.landed)
                            .num("fallTime", freefall_.fallTime))
        .group(
            "derivative", Fields(env)
                              .num("velocity", derivative_.velocity)
                              .num("acceleration", derivative_.acceleration)
                              .num("jerk", derivative_.jerk))
        .group(
            "spin",
            Fields(env)
                .vec("velocity", spin_.x.velocity, spin_.y.velocity, spin_.z.velocity)
                .vec("angle", spin_.x.angle, spin_.y.angle, spin_.z.angle)
                .vec(
                    "revolutions", spin_.x.revolutions, spin_.y.revolutions,
                    spin_.z.revolutions)
                .vec(
                    "turns", static_cast<double>(spin_.x.turns),
                    static_cast<double>(spin_.y.turns), static_cast<double>(spin_.z.turns))
                .vec(
                    "direction", spin_.x.direction, spin_.y.direction, spin_.z.direction))
        .group(
            "orientation", Fields(env)
                               .num("tilt", tiltRoll_.current_tilt_value())
                               .num("roll", tiltRoll_.current_roll_value()))
        .group(
            "rhythm", Fields(env)
                          .flag("onset", rhythm_.onset)
                          .num("onsetCount", rhythm_.onsetCount)
                          .num("interval", rhythm_.interval)
                          .num("frequency", rhythm_.frequency)
                          .num("period", rhythm_.period)
                          .num("tempo", rhythm_.tempo)
                          .num("figure", rhythm_.figure)
                          .num("subdivision", rhythm_.subdivision)
                          .num("beat", rhythm_.beat)
                          .num("bar", rhythm_.bar)
                          .vec(
                              "timeSignature", rhythm_.timeSignatureNumerator,
                              rhythm_.timeSignatureDenominator))
        .group(
            "ribbon", Fields(env)
                          .num("position", ribbon_.position)
                          .num("velocity", ribbon_.velocity)
                          .num("direction", ribbon_.direction)
                          .flag("touched", ribbon_.touched)
                          .flag("tap", ribbon_.tap))
        .group(
            "multitouch", Fields(env)
                              .num("distance", multitouch_.distance)
                              .num("scale", multitouch_.scale)
                              .num("spread", multitouch_.spread)
                              .num("rotation", multitouch_.rotation)
                              .num("angle", multitouch_.angle)
                              .num("distanceDelta", multitouch_.distanceDelta)
                              .num("rotationDelta", multitouch_.rotationDelta)
                              .flag("engaged", touchCount > 1))
        .group(
            "button", Fields(env)
                          .num("count", button_.count)
                          .flag("press", button_.press)
                          .num("tap", button_.tap)
                          .num("doubleTap", button_.doubleTap)
                          .num("tripleTap", button_.tripleTap)
                          .flag("hold", button_.hold)
                          .num("pressTime", button_.pressTime))
        .vec("brush", brushRubX_.brush.value, brushRubY_.brush.value)
        .vec("rub", brushRubX_.rub.value, brushRubY_.rub.value)
        .group(
            "pointer", Fields(env)
                           .vec("direction", pointer_.direction)
                           .num("azimuth", pointer_.azimuth)
                           .num("elevation", pointer_.elevation)
                           .vec("rawDirection", pointer_.rawDirection)
                           .flag("aligning", pointer_.aligning))
        .group(
            "dome", Fields(env)
                        .flag("hit", dome_.hit)
                        .num("azimuth", dome_.azimuth)
                        .num("elevation", dome_.elevation)
                        .vec("fisheye", dome_.fisheye.x, dome_.fisheye.y)
                        .vec("equirect", dome_.equirect.x, dome_.equirect.y))
        .group(
            "screen", Fields(env)
                          .flag("hit", screen_.hit)
                          .flag("inside", screen_.inside)
                          .vec("position", screen_.position.x, screen_.position.y))
        .group(
            "sweep", Fields(env)
                         .flag("trigger", sweep_.trigger)
                         .num("direction", sweep_.direction)
                         .num("intensity", sweep_.intensity)
                         .num("count", sweep_.count)
                         .num("smoothed", sweep_.smoothed));

    return out.object();
  }

  puara_gestures::Shake3D shake_;
  puara_gestures::Jab3D jab_;
  puara_gestures::Spin3D spin_;
  puara_gestures::Envelope envelope_;
  puara_gestures::Impact impact_;
  puara_gestures::Stillness stillness_;
  puara_gestures::Segmenter segmenter_;
  puara_gestures::Freefall freefall_;
  puara_gestures::Derivative derivative_;
  puara_gestures::Rhythm rhythm_;
  puara_gestures::MultiTouch multitouch_;
  puara_gestures::Ribbon ribbon_;
  puara_gestures::Tilt_Roll tiltRoll_;
  puara_gestures::Button button_;
  puara_gestures::BrushRubDetector brushRubX_;
  puara_gestures::BrushRubDetector brushRubY_;
  puara_gestures::Pointer pointer_;
  puara_gestures::PointerSphere dome_;
  puara_gestures::PointerPlane screen_;
  puara_gestures::Sweep sweep_;

  std::chrono::steady_clock::time_point lastUpdate_{};
  bool timed_ = false;
  bool centreHeld_ = false;
  bool alignHeld_ = false;

  double gravity_[3] = {0, 0, 0};
  bool gravitySeeded_ = false;
  bool pairHeld_ = false;
};

Napi::Object InitAll(Napi::Env env, Napi::Object exports)
{
  exports.Set("Bank", Bank::Init(env));
  return exports;
}

} // namespace

NODE_API_MODULE(puara_gestures, InitAll)
