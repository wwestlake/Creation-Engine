# Weather and clouds

Weather is part of the environmental volume system (docs/ENVIRONMENT_VOLUMES.md):

- A **global** EnvironmentVolume is the world's weather.
- A box volume is local weather, such as a storm over a hill, a snowy pass, or a clear valley inside a rainy world.
- Volumes blend by priority, by edge `blend` and by `transition`, the same way fog does. Walking out of a storm therefore
  eases out of it.

## Fields

- `precipitation` (0 to 1): how hard it rains or snows. For this field, `snow` and `clouds`, a value below 0 (the default)
  leaves that part of the weather to the volumes beneath. A fog bank therefore does not clear the sky.
- `snow`: 0 is rain and 1 is snow.
- `clouds` (0 to 1): sky cover. It greys the sky and dims the sun, like the `overcast` presentation key; the stronger of the
  two applies. A drifting cloud layer is drawn in the sky.
- `wind` (the same field as smoke): blows the falling rain and snow.
- Weather volumes can also carry the haze, light shafts and audio fields of any volume, for example a muffled, wet-sounding
  storm.

FRust changes weather at run time with the same calls as other volumes. For example,
`engine_client_volume_set("World_Weather", "precipitation", 0.8)`.

## Drawing

While the camera's medium has precipitation and the camera is not under water, rain or snow falls in a box over the
camera. Rain is drawn as stretched streaks and snow as spinning flakes. Both are particles (docs/PARTICLES.md), seen through
fog like other particles.

`game.client.inspect` reports `volumes.precipitationRate` and `volumes.clouds`.

## Not done

- Rain and wind sounds: the Suite has no audio clips for these yet.
- Wet surfaces.
- Lightning.
- Clouds casting shadows.
