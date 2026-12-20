FROM bluenviron/mediamtx:1 AS mtx

FROM node:22-alpine
WORKDIR /app

COPY --from=mtx /mediamtx /usr/local/bin/mediamtx
COPY cloud/ /app/cloud/
RUN chmod +x /app/cloud/start.sh

ENV PORT=8080
ENV STREAM_KEY=ps4
EXPOSE 8080 1935

CMD ["/app/cloud/start.sh"]
