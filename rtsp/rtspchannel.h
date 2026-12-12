#ifndef RTSPCHANNEL_H
#define RTSPCHANNEL_H

#include <QObject>
#include <QUdpSocket>
#include <QThread>
#include <QTimer>

#include "sdp/sdp.h"
#include "rtsp/rtsp.h"
#include "rtsp/rtspstream.h"

namespace NS_RSTP {

/**
* @brief Канал вещания камеры
*/
class RTSP_Channel: public QObject
{
  Q_OBJECT

public:
  RTSP_Channel(RTSP *rtsp, SDP::sMedia *media, const QUrl &controlUrl);
  ~RTSP_Channel();

  int id();
  QByteArray session();

  SDP::sMedia *sdpMedia();
  RTSPStream *getStreamer();

  friend class RTSP;

signals:
  void connected();
  void disconnected();
  void errored();
  void toTeardown(int channel); //-- Заканчиваем передачу

  void setuped(); //-- Создали канал для передачи
  void played(); //-- Начали передачу
  void teardowned(); //-- Закончили передачу
  void alived(); //-- Мы ещё живы и ведём передачу

public slots:
  void setup(int port);
  void setTransport(RTSPStream::Transport transport);
  void play();
  void teardown();
  void alive();

private slots:
  void onStreamError();
  int onRTSPReply(RTSP::METHODS method, RTSP::THeaders headers);

private:
  bool isTcpTransport() const;

  RTSP *_rtsp =nullptr;
  int _id;
  QByteArray _session;
  SDP::sMedia *_sdpMedia =nullptr;
  QUrl _controlUrl; //-- Адрес медиатрека для SETUP
  QTimer *_aliveTimer =nullptr;
  QThread *_streamerThread =nullptr;
  RTSPStream *_streamer =nullptr;
  RTSPStream::Transport _transport =RTSPStream::UDP;
  bool _alived =false;
};
}
#endif // RTSPCHANNEL_H
