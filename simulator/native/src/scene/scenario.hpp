#pragma once
#include "core/fields.hpp"
#include "core/math.hpp"

// Every field of a scenario document. The loaders, the reference that
// native-sim-map prints and the map editor all take their limits from here.
// U is a map unit, roughly a metre. Angles are in radians in the document.
namespace sim::scenario {
constexpr Field number(const char* name, double low, double high, const char* unit, const char* about, const char* usual = nullptr) {
    return {name,FieldType::number,about,low,high,unit,usual};
}
constexpr Field text(const char* name, const char* about, const char* usual = nullptr, double least = 0) {
    return {name,FieldType::text,about,least,0,"",usual};
}
constexpr Field flag(const char* name, const char* about, const char* usual = nullptr) { return {name,FieldType::flag,about,0,0,"",usual}; }
constexpr Field color(const char* name, const char* about, const char* usual = nullptr) { return {name,FieldType::color,about,0,255,"",usual}; }
constexpr Field choice(const char* name, const char* choices, const char* about, const char* usual) {
    return {name,FieldType::choice,about,0,0,"",usual,choices};
}
constexpr Field object(const char* name, const FieldGroup& inner, const char* about, const char* usual = nullptr) {
    return {name,FieldType::object,about,0,0,"",usual,"",&inner};
}
constexpr Field list(const char* name, double least, double most, const FieldGroup& inner, const char* about, const char* usual = nullptr) {
    return {name,FieldType::list,about,least,most,"",usual,"",&inner};
}

constexpr double turn = 2*pi, most_objects = 1000, most_movable = 32;

inline constexpr Field position_fields[] = {
    number("x",-1000,1000,"U","East is positive"), number("y",0,1000,"U","Height"), number("z",-1000,1000,"U","South is positive")};
inline constexpr Field direction_fields[] = {
    number("x",-1000,1000,"U","East"), number("y",.001,1000,"U","Up, towards the light"), number("z",-1000,1000,"U","South")};
inline constexpr FieldGroup position = field_group(position_fields), direction = field_group(direction_fields);

inline constexpr Field directional_fields[] = {
    object("direction",direction,"Points to the light","{\"x\": -0.5, \"y\": 1, \"z\": 0.25}"),
    number("intensity",0,4,"","Brightness","1"),
    number("shadowStrength",0,1,"","0 for no shadow","0.7272727272727273"),
    number("shadowSoftness",0,1,"","Width of the edge of a shadow","0.002")};
inline constexpr Field point_fields[] = {
    object("position",position,"Place of the lamp"),
    color("color","RGB color of the light","[255, 255, 255]"),
    number("intensity",0,16,"","Brightness","1"),
    number("range",.01,100,"U","Distance at which the light has faded","4"),
    number("shadowStrength",0,1,"","0 for no shadow","1"),
    number("shadowSoftness",0,1,"U","Half the width of the lamp","0")};
inline constexpr FieldGroup directional = field_group(directional_fields), point = field_group(point_fields);

inline constexpr Field light_fields[] = {
    number("lux",1,100000,"lux","Illuminance on white. Only PiCar rendering exposes for it","300"),
    number("ambient",0,4,"","Light from everywhere",""),
    list("directionals",1,8,directional,"Distant lights such as the sun",""),
    list("points",0,8,point,"Lamps",""),
    number("contactStrength",0,1,"","Darkening where surfaces meet","0"),
    object("direction",direction,"Short form for a single light without ambient, directionals, points or contactStrength",""),
    number("shadowStrength",0,1,"","Short form only",""),
    number("shadowSoftness",0,1,"","Short form only","")};
inline constexpr FieldGroup light = field_group(light_fields);

inline constexpr Field motion_fields[] = {
    number("massKg",.02,50,"kg","Mass of a loose object"), number("friction",.05,1.5,"","Friction coefficient")};
inline constexpr FieldGroup motion = field_group(motion_fields);

inline constexpr Field obstacle_fields[] = {
    text("id","Name in messages and patches. Use each name once"),
    number("x",-1000,1000,"U","Center, east is positive"), number("z",-1000,1000,"U","Center, south is positive"),
    number("width",.001,2000,"U","Extent along x before the rotation"), number("depth",.001,2000,"U","Extent along z before the rotation"),
    number("height",.001,1000,"U","From the floor up"),
    number("rotationRadians",-turn,turn,"rad","Counterclockwise from above"),
    flag("boundary","true for the wall material, false for the obstacle material")};
inline constexpr Field instance_fields[] = {
    text("id","Name in messages and patches. Use each name once"),
    text("asset","Object of the catalog. native-sim-map objects lists them"),
    number("x",-1000,1000,"U","Center, east is positive"), number("z",-1000,1000,"U","Center, south is positive"),
    number("rotationRadians",-turn,turn,"rad","Counterclockwise from above"),
    text("material","Material for every part",""), color("color","RGB color for every part, keeping the texture",""),
    object("motion",motion,"Makes the object movable while fidelity.objectMotion is on","")};
inline constexpr FieldGroup obstacle = field_group(obstacle_fields), instance = field_group(instance_fields);

inline constexpr Field map_fields[] = {
    number("columns",1,1000,"U","Width of the room, centered on x = 0"), number("rows",1,1000,"U","Depth of the room, centered on z = 0"),
    list("obstacles",0,most_objects,obstacle,"Boxes and walls. Required without instances",""),
    list("instances",0,most_objects,instance,"Objects of the catalog",""),
    object("light",light,"Lamps and daylight",""),
    text("floorMaterial","Material of the floor","\"floor\"")};
inline constexpr FieldGroup map = field_group(map_fields);

inline constexpr Field spawn_fields[] = {
    number("x",-1000,1000,"U","Center of the car"), number("z",-1000,1000,"U","Center of the car"),
    number("headingRadians",-turn,turn,"rad","0 faces east, -1.5708 north, 1.5708 south")};
inline constexpr Field tour_fields[] = {
    number("x",-1000,1000,"U","Center of the car"), number("z",-1000,1000,"U","Center of the car"),
    number("headingRadians",-turn,turn,"rad","As in spawn"), number("steering",-1,1,"","Constant steering, left is positive")};
inline constexpr FieldGroup spawn = field_group(spawn_fields), tour = field_group(tour_fields);

inline constexpr Field vehicle_fields[] = {
    number("speedUnitsPerFrame",0,10,"U/step","Distance per step at full throttle with the ideal drive model"),
    number("wheelbase",.001,10,"U","Distance between the axles. Longer turns wider"),
    number("radius",.001,10,"U","Size of the car. The body is 1.31 x 1.81 times this"),
    number("maxSteeringAngleRadians",0,70*pi/180,"rad","Angle of the front wheels at full lock")};
inline constexpr FieldGroup vehicle = field_group(vehicle_fields);

inline constexpr Field camera_fields[] = {
    number("height",.001,10,"U","Lens above the floor"),
    number("pitchDownRadians",-pi/2+.01,pi/2-.01,"rad","0 looks ahead, positive looks down"),
    number("verticalFovDegrees",10,150,"deg","Vertical field of view of the normal lens"),
    number("near",.001,10,"U","Closest visible distance"), number("far",.002,2000,"U","Farthest visible distance, beyond near"),
    number("barrelDistortion",0,.5,"","Curvature of the normal lens"), number("vignette",0,1,"","Darker corners"),
    number("fisheyeFovDegrees",0,170,"deg","Horizontal field of a fisheye lens from 40, which replaces the normal lens. 0 for none","0")};
inline constexpr FieldGroup camera = field_group(camera_fields);

inline constexpr Field material_fields[] = {
    color("floor","RGB color of the plain floor"), color("obstacle","RGB color of boxes"), color("wall","RGB color of walls"),
    {"seed",FieldType::whole,"Selects the texture grain and PiCar sensor noise",0,4294967295.0},
    number("textureScale",.01,100,"","Size of the grain")};
inline constexpr FieldGroup materials = field_group(material_fields);

inline constexpr Field rc_fields[] = {
    number("fullSpeed",0,25,"U/s","Forward speed at full throttle, 0 or from 0.01","2.22"),
    number("reverseRatio",.05,1,"","Reverse speed as a share of forward speed","0.6"),
    number("acceleration",.01,100,"U/s2","From rest at full throttle","5"),
    number("brakeDeceleration",0,100,"U/s2","Added by a full opposing command","8"),
    number("coastDeceleration",.01,50,"U/s2","Rolling resistance","0.65"),
    number("drag",0,20,"1/s","Speed loss in proportion to speed","1.4"),
    number("deadband",0,.9,"","Throttle below this does nothing","0.06"),
    number("reverseDelaySeconds",0,5,"s","Rest before changing direction","0.12"),
    number("servoRate",.01,100,"1/s","Steering travel per second, 1 is from center to lock","5"),
    number("servoTimeSeconds",0,2,"s","Settling time of the steering","0.055"),
    number("lateralAcceleration",.01,100,"U/s2","Grip in turns. Less turns wider at speed","4.5")};
inline constexpr FieldGroup rc = field_group(rc_fields);

inline constexpr Field fidelity_fields[] = {
    choice("floorTexture","map plain wood carpet","Look of the floor. map keeps map.floorMaterial","\"map\""),
    flag("raisedFloor","A low platform ahead of the spawn","false"),
    number("startupLagMs",0,5000,"ms","Delay before the motor engages","0"),
    choice("driveModel","ideal rc","ideal moves at once, rc adds motor, servo and grip","\"ideal\""),
    flag("objectMotion","Objects with a motion entry move when hit","false"),
    object("rc",rc,"Tuning of the rc drive model","")};
inline constexpr FieldGroup fidelity = field_group(fidelity_fields);

inline constexpr Field document_fields[] = {
    text("scenarioId","Name of the scenario in recordings",nullptr,1),
    number("fps",1,1000,"Hz","Simulation steps per second"),
    object("map",map,"Room, objects and light"), object("spawn",spawn,"Where the car starts"),
    object("vehicle",vehicle,"The car"), object("camera",camera,"The front camera"),
    object("materials",materials,"Basic colors and grain"),
    object("fidelity",fidelity,"Floor, drive model and delays",""),
    object("tour",tour,"Another start for the camera tour","")};
inline constexpr FieldGroup document = field_group(document_fields);
}
