#ifndef RTSPSTREAM_H
#define RTSPSTREAM_H

#include <QObject>
#include <QUdpSocket>
#include <QTimer>

#include "interfaces/irtppacket.h"
#include "interfaces/iqrtspstream.h"

namespace NS_RSTP {

/**
* @brief Общий для стримеров, сдесь собираем готовые фреймы из RTP пакетов
*/
class RTSPStream: public IQRTSPStream
{    
  Q_OBJECT
public:
  enum Transport {
    UDP,
    TCP
  };

  explicit RTSPStream(QObject *parent =nullptr);
  ~RTSPStream();

  void setPort(int port);
  void setTransport(Transport transport);

  void onFinished();

signals:
  void completed();
  void connected();
  void disconnected();
  void errored();

public slots:
  void start();
  void processPacket(QByteArray ba);

private slots:
  void goError();
  void onReadyRead();

private:
  int _port =0;
  Transport _transport =UDP;
  QUdpSocket *_socket =nullptr;
};

}
#endif // RTSPSTREAM_H
