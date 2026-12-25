// N-API binding around puara-gestures, so puara-server can drive the real C++
// descriptors instead of the JS ports in src/shared/gestures.js.
//
// One `Bank` per connected phone. The bridge hands it a frame of raw sensor and
// touch data at its tick and gets back every descriptor's outputs, which it then
// emits over OSC and publishes for the dashboard. The descriptors time
// themselves from the C++ monotonic clock, so a Bank must be fed in real time.
//
// A phone browser gives no raw magnetometer reading, which rules out Heading,
// Tilt and Roll, and phones have no pressure sensor, which rules out Breath.
//
// "Add a descriptor" in docs/GESTURE-TESTER.md lists the places to edit.

#include <napi.h>
#include <puara/gestures.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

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
// object leaves the rest of the tuning alone.
template <typename T>
void readInto(const Napi::Object& object, const char* key, T& target)
{
  target = static_cast<T>(numberAt(object, key, static_cast<double>(target)));
}

// The numbers of a JS array, 0 for each one that is missing.
template <std::size_t N>
std::array<double, N> numbersIn(const Napi::Value& value)
{
  std::array<double, N> numbers{};
  if(!value.IsArray())
    return numbers;
  const Napi::Array array = value.As<Napi::Array>();
  for(uint32_t i = 0; i < N && i < array.Length(); i++)
  {
    const Napi::Value entry = array.Get(i);
    if(entry.IsNumber())
      numbers[i] = entry.As<Napi::Number>().DoubleValue();
  }
  return numbers;
}

puara_gestures::Coord2D pairIn(const Napi::Value& value)
{
  const auto [x, y] = numbersIn<2>(value);
  return {x, y};
}

puara_gestures::Coord3D vectorIn(const Napi::Value& value)
{
  const auto [x, y, z] = numbersIn<3>(value);
  return {x, y, z};
}

double magnitude(const puara_gestures::Coord3D& v)
{
  return std::hypot(v.x, v.y, v.z);
}

// What a phone sent since the last tick.
struct Frame
{
  puara_gestures::Coord3D accel; // m/s^2, gravity included
  puara_gestures::Coord3D gyro;  // deg/s, in the phone's order: about z, x and y
  int touchCount = 0;
  puara_gestures::Coord2D primary;   // first finger
  puara_gestures::Coord2D secondary; // second finger

  bool touched() const { return touchCount > 0; }
};

Frame readFrame(const Napi::Object& object)
{
  Frame frame;
  frame.accel = vectorIn(object.Get("accel"));
  frame.gyro = vectorIn(object.Get("gyro"));

  const Napi::Value touches = object.Get("touches");
  if(touches.IsArray())
  {
    const Napi::Array fingers = touches.As<Napi::Array>();
    frame.touchCount = static_cast<int>(fingers.Length());
    frame.primary = pairIn(fingers.Get(0u));
    frame.secondary = pairIn(fingers.Get(1u));
  }
  return frame;
}

// A JS object under construction. Chainable so a descriptor's outputs read as
// its list of names and values.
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
    // The constants without a control on the dashboard. The bridge passes all
    // the others, with their defaults (NATIVE_PARAMS in
    // src/shared/native-gestures.js).
    segmenter_.minActiveSamples = 3;
    segmenter_.minSilentSamples = 5;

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

    const Frame frame = readFrame(info[0].As<Napi::Object>());
    updateMovement(frame);
    updateOrientation(frame);
    updateTouch(frame);
    return describe(env, frame);
  }

  // Gravity-free acceleration, from a running estimate of gravity.
  puara_gestures::Coord3D withoutGravity(const puara_gestures::Coord3D& accel)
  {
    if(!gravitySeeded_)
      gravity_ = accel;
    gravitySeeded_ = true;
    gravity_.x += (accel.x - gravity_.x) * kGravityAlpha;
    gravity_.y += (accel.y - gravity_.y) * kGravityAlpha;
    gravity_.z += (accel.z - gravity_.z) * kGravityAlpha;
    return {accel.x - gravity_.x, accel.y - gravity_.y, accel.z - gravity_.z};
  }

  void updateMovement(const Frame& frame)
  {
    const puara_gestures::Coord3D movement = withoutGravity(frame.accel);
    shake_.update(movement);
    jab_.update(movement);

    const double activity = magnitude(movement);
    envelope_.update(activity);
    impact_.update(activity);
    stillness_.update(activity);
    segmenter_.update(activity);
    derivative_.update(activity);

    // Free fall needs the total: a weightless phone reads about 0.
    freefall_.update(magnitude(frame.accel));
  }

  void updateOrientation(const Frame& frame)
  {
    spin_.update(frame.gyro);
    tiltRoll_.update(frame.accel);
  }

  void updateTouch(const Frame& frame)
  {
    // The touch surface stands for a button. Rhythm reads each touch, because
    // Button reports a tap late and joins the quick ones into one double tap.
    const int button = frame.touched() ? 1 : 0;
    button_.update(button);
    rhythm_.update(button);
    ribbon_.update(frame.primary.x, frame.touched());
    brushRubX_.update(frame.primary.x);
    brushRubY_.update(frame.primary.y);

    const bool pair = frame.touchCount > 1;
    // A new pair of fingers starts with reset(), so that the first update takes
    // the reference. anchor() would keep the geometry of the previous pair.
    if(pair && !pairHeld_)
      multitouch_.reset();
    if(pair)
      multitouch_.update(frame.primary, frame.secondary);
    pairHeld_ = pair;
  }

  // One object per tick. Keys are the OSC leaf names the bridge emits, so the
  // namespace and this function are read side by side.
  Napi::Object describe(Napi::Env env, const Frame& frame)
  {
    const auto shake = shake_.current_value();
    const auto jab = jab_.current_value();

    Fields out(env);
    out.vec("shake", shake.x, shake.y, shake.z)
        .vec("jab", jab.x, jab.y, jab.z)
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
                    static_cast<double>(spin_.y.turns), static_cast<double>(spin_.z.turns)))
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
                          .num("tempo", rhythm_.tempo))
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
                              .flag("engaged", frame.touchCount > 1))
        .group(
            "button", Fields(env)
                          .num("count", button_.count)
                          .flag("press", button_.press)
                          .flag("tap", button_.tap > 0)
                          .flag("doubleTap", button_.doubleTap > 0)
                          .flag("tripleTap", button_.tripleTap > 0)
                          .flag("hold", button_.hold)
                          .num("pressTime", button_.pressTime))
        .vec("brush", brushRubX_.brush.value, brushRubY_.brush.value)
        .vec("rub", brushRubX_.rub.value, brushRubY_.rub.value);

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

  puara_gestures::Coord3D gravity_;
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
