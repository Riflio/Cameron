#ifndef CAMERAS_H
#define CAMERAS_H

#include <QObject>
#include "camera.h"
#include "interfaces/icameras.h"
#include <QCoreApplication>

/**
* @brief Управляем списком камер
*/
class Cameras: public QObject, public ICameras
{
  Q_OBJECT
public:
  explicit Cameras(QObject *parent = 0);
  virtual ~Cameras();
  ICamera * newCam(int id) override;
  ICamera * getCam(int id) override;

  TCams getCams() override;
  ISDP * getTotalSDP(int trackId) override;

signals:

public slots:

private:
  TCams _cams;
  struct SDPVersion {
    long sessionId =0;
    long version =0;
    QList<SDP::sMedia> medias;
  };
  QHash<int, SDPVersion> _sdpVersions; //-- Состояние описаний: весь список камер (-1) или отдельный трек
  long _lastSdpSessionId =0;


};

#endif // CAMERAS_H
