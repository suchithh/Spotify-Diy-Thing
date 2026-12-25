#pragma once

#include <WiFiUdp.h>

struct DeskGame {
  char name[64];
  int cpu;
  int gpu;
  int temperature;
};

static bool readDeskGame(WiFiUDP &udp, DeskGame &game)
{
  const int size = udp.parsePacket();
  if (size <= 0)
    return false;
  char payload[384];
  const int length = udp.read(reinterpret_cast<uint8_t *>(payload), sizeof(payload) - 1);
  if (length != size)
    return false;
  payload[length] = '\0';
  StaticJsonDocument<512> data;
  if (deserializeJson(data, payload, length) || data["type"] != "game-monitor/1" ||
      !data["name"].is<const char *>())
    return false;
  const int cpu = data["cpu"] | -1;
  const int gpu = data["gpu"] | -1;
  const int temperature = data["temperature"] | -1;
  if (cpu < -1 || cpu > 100 || gpu < -1 || gpu > 100 || temperature < -1 || temperature > 130)
    return false;
  strlcpy(game.name, data["name"], sizeof(game.name));
  game.cpu = cpu;
  game.gpu = gpu;
  game.temperature = temperature;
  return true;
}
